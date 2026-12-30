// Replacement models in the zone renderer's build (render/zone_renderer.h): each mesh once, drawn instanced at its
// placements, its levels of detail kept apart.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include <doctest/doctest.h>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/cloth_sheet.h"
#include "assets/texture.h"
#include "assets/ground_refine.h"
#include "assets/zone.h"
#include "core/byte_io.h"
#include "game/iso_camera.h"
#include "render/camera.h"
#include "render/cloth_room.h"
#include "render/culling.h"
#include "render/zone_build.h"
#include "render/zone_geometry.h"
#include "render/zone_surface.h"
#include "render/zone_renderer.h"

using namespace hailstone;

namespace {

// A quad of two triangles in `parts` levels of detail, each its own copy of the quad.
assets::Mesh quad_model(int levels) {
    assets::Mesh m;
    assets::Material mat;
    mat.name = "bark";
    mat.frames = {"bark.dds"};
    m.materials.push_back(mat);
    for (int l = 0; l < levels; ++l) {
        const auto base = static_cast<std::uint32_t>(m.vertices.size());
        for (glm::vec3 p : {glm::vec3(0, 0, 0), glm::vec3(1, 0, 0), glm::vec3(1, 0, 5), glm::vec3(0, 0, 5)}) {
            assets::Vertex v;
            v.position = p;
            v.normal = {0, -1, 0};
            m.vertices.push_back(v);
        }
        assets::MeshPart part;
        part.first_index = static_cast<std::uint32_t>(m.indices.size());
        part.index_count = 6;
        part.lod_near = l == 0 ? 0.0f : 100.0f * static_cast<float>(l);
        part.lod_far = l + 1 == levels ? 1e6f : 100.0f * static_cast<float>(l + 1);
        if (levels == 1) part.lod_near = part.lod_far = 0.0f;
        m.parts.push_back(part);
        for (std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) m.indices.push_back(base + i);
    }
    return m;
}

assets::Zone zone_with(int placements, int levels) {
    assets::Zone zone;
    zone.objects["TREE_ACTORDEF"] = quad_model(1);
    zone.draw_objects["TREE_ACTORDEF"] = quad_model(levels);
    for (int i = 0; i < placements; ++i) {
        assets::Placement p;
        p.actor = "TREE_ACTORDEF";
        p.transform = glm::translate(glm::mat4(1.0f), glm::vec3(300.0f * static_cast<float>(i), 0.0f, 0.0f));
        p.vertex_colors.assign(4, 0xff808080u);
        zone.placements.push_back(p);
    }
    return zone;
}

// A flag 24 units long and 12 high beside an upright pole at x = 0 (vertices 0..3): a cloth of 2 x 1 cells drawn from
// both sides on the same vertices, as the game's are. `reverse`: it flies towards -x.
assets::Mesh flag_model(bool reverse = false) {
    assets::Mesh m;
    assets::Material pole, cloth;
    pole.name = "pole";
    pole.frames = {"pole.dds"};
    cloth.name = "cloth";
    cloth.frames = {"cloth.dds"};
    cloth.blend = assets::BlendMode::Masked;
    m.materials = {pole, cloth};
    const auto add = [&](float x, float z, std::uint8_t moves) {
        assets::Vertex v;
        v.position = {reverse ? -x : x, 0.0f, z};
        v.uv = {x / 24.0f, z};
        m.vertices.push_back(v);
        m.cloth.push_back(moves);
    };
    for (float z : {0.0f, 30.0f})
        for (float x : {-0.5f, 0.5f}) add(x, z, 0);
    for (float z : {18.0f, 30.0f})
        for (float x : {0.0f, 12.0f, 24.0f}) add(x, z, 1);
    m.indices = {0, 1, 3, 0, 3, 2};
    for (std::uint32_t c : {4u, 5u})
        for (std::uint32_t i : {c, c + 1, c + 4, c, c + 4, c + 3, c, c + 4, c + 1, c, c + 3, c + 4}) m.indices.push_back(i);
    assets::MeshPart part;
    part.index_count = 6;
    m.parts.push_back(part);
    part.first_index = 6;
    part.index_count = 24;
    part.material = 1;
    m.parts.push_back(part);
    return m;
}

} // namespace

TEST_CASE("flags: the cloth is cut finer without gaps, a side at a time, and the pole is left alone") {
    for (bool reverse : {false, true}) {
        CAPTURE(reverse);
        const auto mesh = flag_model(reverse);
        const auto flag = render::flag_cloth(mesh);
        REQUIRE(flag);
        CHECK(flag->length == doctest::Approx(24.0f));
        CHECK(flag->fly.x == doctest::Approx(reverse ? -1.0f : 1.0f));
        CHECK(std::abs(flag->hoist) < 1e-3f);
        const auto& out = flag->mesh;
        REQUIRE(out.parts.size() == 2);
        CHECK(out.parts[0].index_count == 6);
        REQUIRE(out.parts[1].index_count == 24 * 16);
        CHECK(std::equal(mesh.indices.begin(), mesh.indices.begin() + 6, out.indices.begin()));
        // Shared along every edge: a 9 x 5 grid for each side.
        CHECK(flag->added.size() == 2 * 9 * 5);
        CHECK(flag->sources.size() == flag->added.size());
        CHECK(out.vertices.size() == mesh.vertices.size() + flag->added.size());
        // Each triangle keeps its side: its vertices' normal is the one its winding shows (clockwise from the front).
        bool sides = true;
        for (std::size_t i = out.parts[1].first_index; i < out.indices.size(); i += 3) {
            const auto& a = out.vertices[out.indices[i]];
            const auto& b = out.vertices[out.indices[i + 1]];
            const auto& c = out.vertices[out.indices[i + 2]];
            sides &= glm::dot(glm::cross(b.position - a.position, c.position - a.position), a.normal) < 0.0f;
            sides &= a.normal == b.normal && a.normal == c.normal;
        }
        CHECK(sides);
    }
}

TEST_CASE("flags: only a cloth standing out from an upright pole or hanging from a bar moves") {
    CHECK_FALSE(render::flag_cloth(quad_model(1))); // no cloth
    auto banner = flag_model();
    for (std::size_t i = 0; i < 4; ++i) banner.vertices[i].position.x = i % 2 ? 26.0f : -2.0f; // a crossbar over it
    const auto hanging = render::flag_cloth(banner);
    REQUIRE(hanging);
    CHECK(hanging->hangs);
    CHECK(hanging->length == doctest::Approx(12.0f));
    CHECK(hanging->share({12.0f, 0.0f, 30.0f}) == doctest::Approx(0.0f));
    CHECK(hanging->share({12.0f, 0.0f, 18.0f}) == doctest::Approx(1.0f));
    CHECK_FALSE(render::flag_cloth(flag_model())->hangs);
    for (std::size_t i = 0; i < 4; ++i) banner.vertices[i].position.z -= 8.0f; // across its middle, not its top
    CHECK_FALSE(render::flag_cloth(banner));
    auto middle = flag_model();
    for (std::size_t i = 0; i < 4; ++i) middle.vertices[i].position.x += 12.0f;
    CHECK_FALSE(render::flag_cloth(middle));
    auto thick = flag_model();
    thick.vertices[5].position.y = 12.0f;
    CHECK_FALSE(render::flag_cloth(thick));
    auto damaged = flag_model();
    damaged.cloth.pop_back();
    CHECK_FALSE(render::flag_cloth(damaged));
}

TEST_CASE("flags: a placed flag's vertices carry its ripple from the pole to the free edge") {
    const auto flag = render::flag_cloth(flag_model());
    REQUIRE(flag);
    const std::size_t original = flag->mesh.vertices.size() - flag->added.size();
    const auto placed = [&](const glm::mat4& transform) {
        std::vector<render::ZoneGpuVertex> out(flag->mesh.vertices.size());
        for (std::size_t i = 0; i < out.size(); ++i) {
            out[i].position = glm::vec3(transform * glm::vec4(flag->mesh.vertices[i].position, 1.0f));
            out[i].color = i == 4 ? 0xff000000u : 0xff808080u; // the cloth's lower corner at the pole is dark
        }
        render::wave_flag(*flag, transform, out);
        return out;
    };
    // Turned a quarter and twice the size: it flies along y, across x.
    auto transform = glm::translate(glm::mat4(1.0f), glm::vec3(100.0f, 50.0f, 0.0f));
    transform = glm::rotate(transform, glm::radians(90.0f), glm::vec3(0, 0, 1));
    transform = glm::scale(transform, glm::vec3(2.0f));
    const auto out = placed(transform);
    for (std::size_t i = 0; i < original; ++i) CHECK(out[i].sway() == glm::vec4(0.0f)); // the pole and the old cloth
    std::size_t between = 0;
    for (std::size_t i = original; i < out.size(); ++i) {
        const auto sway = out[i].sway();
        CHECK(sway.w == doctest::Approx(48.0f));
        CHECK(sway.z < 0.0f); // what tells the shaders a flag from a plant
        CHECK(-sway.z == doctest::Approx((out[i].position.y - 50.0f) / 48.0f).epsilon(0.001));
        CHECK(std::abs(sway.y) < 1e-3f);
        CHECK(glm::length(glm::vec2(sway)) > 0.999f);
        CHECK(glm::length(glm::vec2(sway)) < 2.0f);
        CHECK((out[i].color >> 24) == 0xffu);
        const auto shade = out[i].color & 0xffu;
        CHECK(shade <= 0x80u);
        between += shade > 0 && shade < 0x80u;
    }
    CHECK(between > 0); // the baked light blends across a cell
    // Lying on its side, it stands still.
    const auto lying = placed(glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(0, 1, 0)));
    for (const auto& v : lying) CHECK(v.sway() == glm::vec4(0.0f));
}

// flag_model's cloth hanging from a bar 28 units wide instead: x 0..24, z 18..30.
assets::Mesh banner_model() {
    auto m = flag_model();
    for (std::size_t i = 0; i < 4; ++i) m.vertices[i].position = {i % 2 ? 26.0f : -2.0f, 0.0f, i < 2 ? 30.0f : 31.0f};
    return m;
}

TEST_CASE("banners: a placed one's vertices carry its drop, its room and its open air") {
    const auto flag = render::flag_cloth(banner_model());
    REQUIRE(flag);
    REQUIRE(flag->hangs);
    const std::size_t original = flag->mesh.vertices.size() - flag->added.size();
    const auto placed = [&](const glm::mat4& transform, const render::ClothRoom& room) {
        std::vector<render::ZoneGpuVertex> out(flag->mesh.vertices.size());
        render::wave_flag(*flag, transform, out, room);
        return out;
    };
    const auto transform = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(100.0f, 50.0f, 0.0f)), glm::vec3(2.0f));
    for (const auto& room : {render::ClothRoom{}, render::ClothRoom{0.12f, 0.05f, 0.25f}, render::ClothRoom{0.0f, 0.0f, 0.0f}}) {
        CAPTURE(room.open);
        const auto out = placed(transform, room);
        for (std::size_t i = 0; i < original; ++i) CHECK(out[i].sway() == glm::vec4(0.0f));
        for (std::size_t i = original; i < out.size(); ++i) {
            const auto sway = out[i].sway();
            CHECK(sway.w == doctest::Approx(24.0f));
            REQUIRE(sway.z <= -2.0f); // what tells it from a flag
            // As lighting.glsl banner_wave reads it.
            const float code = -sway.z - 2.0f, sides = std::floor(code * 0.5f);
            CHECK(code - 2.0f * sides == doctest::Approx((30.0f - flag->mesh.vertices[i].position.z) / 12.0f).epsilon(0.001));
            const float back = std::floor(sides / 16.0f), front = sides - 16.0f * back;
            CHECK(front * 0.012f <= room.front + 1e-4f); // never more than it has
            CHECK(front * 0.012f > room.front - 0.0121f);
            CHECK(back * 0.012f <= room.back + 1e-4f);
            CHECK(back * 0.012f > room.back - 0.0121f);
            const float open = (std::floor(glm::length(glm::vec2(sway)) - 1.0f) + 1.0f) * 0.125f;
            CHECK(open == doctest::Approx(std::max(room.open, 0.125f)));
        }
    }
    const auto lying = placed(glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(1, 0, 0)), {});
    for (const auto& v : lying) CHECK(v.sway() == glm::vec4(0.0f));
}

TEST_CASE("banners: the wall behind one limits its swing, and a closed room its wind") {
    assets::Zone zone;
    zone.objects["POKBANNER500_ACTORDEF"] = banner_model();
    assets::Placement p;
    p.actor = "POKBANNER500_ACTORDEF";
    p.transform = glm::translate(glm::mat4(1.0f), glm::vec3(100.0f, 50.0f, 0.0f));
    zone.placements.push_back(p);
    const auto flag = render::flag_cloth(zone.objects.at(p.actor));
    REQUIRE(flag);
    const auto room = [&] { return render::ClothSurroundings(zone).room(*flag, p.transform); };
    // Nothing about it but its own bar and cloth.
    auto free = room();
    CHECK(free.front == doctest::Approx(render::kClothSwing));
    CHECK(free.back == doctest::Approx(render::kClothSwing));
    CHECK(free.open == doctest::Approx(1.0f));

    const auto wall = [&](glm::vec3 a, glm::vec3 b, glm::vec3 c, glm::vec3 d) {
        assets::Mesh m;
        m.materials.emplace_back();
        for (const auto& at : {a, b, c, d}) {
            assets::Vertex v;
            v.position = at;
            m.vertices.push_back(v);
        }
        m.indices = {0, 1, 2, 0, 2, 3};
        assets::MeshPart part;
        part.index_count = 6;
        m.parts.push_back(part);
        zone.terrain.push_back(m);
    };
    // A wall a unit behind it: the hem, 12 units down, gets a fifth less than that.
    wall({-400, 49, -50}, {600, 49, -50}, {600, 49, 400}, {-400, 49, 400});
    const auto hung = room();
    CHECK(std::max(hung.front, hung.back) == doctest::Approx(render::kClothSwing));
    CHECK(std::min(hung.front, hung.back) == doctest::Approx(0.8f / 12.0f).epsilon(0.01));
    CHECK(hung.open == doctest::Approx(1.0f)); // the wall takes half the sky; that is still open air
    // The other walls and a roof.
    wall({-20, 150, -50}, {220, 150, -50}, {220, 150, 60}, {-20, 150, 60});
    wall({-20, 40, -50}, {-20, 160, -50}, {-20, 160, 70}, {-20, 40, 70});
    wall({220, 40, -50}, {220, 160, -50}, {220, 160, 70}, {220, 40, 70});
    wall({-30, 40, 60}, {230, 40, 60}, {230, 160, 60}, {-30, 160, 60});
    const auto inside = room();
    CHECK(inside.open == doctest::Approx(0.2f));
    CHECK(inside.front == doctest::Approx(hung.front));
    CHECK(inside.back == doctest::Approx(hung.back));
}

TEST_CASE("flags: the zone build cuts a placed flag's cloth, and a banner's by how tall its cells are") {
    assets::Zone zone;
    zone.objects["POKFLAG500_ACTORDEF"] = flag_model();
    assets::Placement p;
    p.actor = "POKFLAG500_ACTORDEF";
    zone.placements.push_back(p);
    const auto triangles = [&] {
        const auto built = render::ZoneRenderer::prepare(zone, render::ZoneRenderOptions{}, 16);
        REQUIRE(built);
        return render::ZoneRenderer::prepared_counts(*built).triangles;
    };
    CHECK(triangles() == 2 + 8 * 16);
    auto& mesh = zone.objects.at("POKFLAG500_ACTORDEF");
    for (std::size_t i = 0; i < 4; ++i) mesh.vertices[i].position.x = i % 2 ? 26.0f : -2.0f;
    CHECK(triangles() == 2 + 8 * 64); // one cell from bar to hem: in eight
    // Three rows, as the game's animated ones have or more: in two.
    mesh.vertices.resize(4);
    mesh.cloth.resize(4);
    mesh.indices.resize(6);
    for (int row = 0; row < 4; ++row)
        for (float x : {0.0f, 24.0f}) {
            assets::Vertex v;
            v.position = {x, 0.0f, 30.0f - 4.0f * static_cast<float>(row)};
            mesh.vertices.push_back(v);
            mesh.cloth.push_back(1);
        }
    for (std::uint32_t c : {4u, 6u, 8u})
        for (std::uint32_t i : {c, c + 1, c + 3, c, c + 3, c + 2}) mesh.indices.push_back(i);
    mesh.parts[1].index_count = 18;
    CHECK(triangles() == 2 + 6 * 4);
}

// A wall with two banners built into it, each of two sides on vertices of their own, below a bar; EQG winding.
assets::Mesh banner_wall() {
    assets::Mesh m;
    m.front_ccw = true;
    m.materials.resize(2);
    m.materials[0].frames = {"wall.dds"};
    m.materials[1].frames = {"dz_shortbanner_c.dds"};
    for (auto& material : m.materials) material.multipass_lighting = true;
    const auto quad = [&](float x, float y, float z, float width, float height, bool back) {
        const auto first = static_cast<std::uint32_t>(m.vertices.size());
        for (const glm::vec2 c : {glm::vec2(0, 0), glm::vec2(1, 0), glm::vec2(1, 1), glm::vec2(0, 1)}) {
            assets::Vertex v;
            v.position = {x + c.x * width, y, z + c.y * height};
            v.color = 0xff405060u;
            m.vertices.push_back(v);
        }
        for (std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) m.indices.push_back(first + (back ? 3 - i : i));
    };
    const auto part = [&](std::uint32_t material, std::uint32_t from) {
        assets::MeshPart p;
        p.first_index = from;
        p.index_count = static_cast<std::uint32_t>(m.indices.size()) - from;
        p.material = material;
        m.parts.push_back(p);
    };
    quad(-200, 20, 0, 400, 100, false);
    for (float x : {-62.0f, 38.0f}) quad(x, 0, 60, 24, 1, false); // the bars
    part(0, 0);
    const auto from = static_cast<std::uint32_t>(m.indices.size());
    for (float x : {-60.0f, 40.0f})
        for (bool back : {false, true}) quad(x, 0, 20, 20, 40, back);
    part(1, from);
    return m;
}

TEST_CASE("banners: those built into the terrain are found by their texture and hang from its bars") {
    auto wall = banner_wall();
    wall.cloth = assets::built_in_cloth(wall);
    REQUIRE(wall.cloth.size() == wall.vertices.size());
    for (std::size_t v = 0; v < wall.cloth.size(); ++v) CHECK(wall.cloth[v] == (v < 12 ? 0 : 1));
    const auto built = render::built_in_cloths(wall);
    REQUIRE(built.cloths.size() == 2);
    CHECK(built.triangles == std::vector<std::uint8_t>{0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1});
    for (const auto& cloth : built.cloths) {
        CHECK(cloth.hangs);
        CHECK(cloth.hoist == 60.0f);
        CHECK(cloth.length == 40.0f);
        CHECK(cloth.mesh.indices.size() == 3 * 4 * 64);
    }

    // No bar over the second: it stays with the terrain.
    auto bare = wall;
    for (std::size_t v = 8; v < 12; ++v) bare.vertices[v].position.z -= 60.0f;
    const auto one = render::built_in_cloths(bare);
    CHECK(one.cloths.size() == 1);
    CHECK(one.triangles == std::vector<std::uint8_t>{0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0});

    // The texture on a drape that is no flat sheet as well, or sewn to the wall: none move.
    auto drape = wall;
    for (std::size_t v : {21u, 25u}) drape.vertices[v].position.y += 15.0f;
    CHECK(assets::built_in_cloth(drape).empty());
    auto sewn = wall;
    sewn.indices[0] = 12;
    CHECK(assets::built_in_cloth(sewn).empty());
    auto plain = wall;
    plain.materials[1].frames = {"flagstone.dds"};
    CHECK(assets::built_in_cloth(plain).empty());
    auto damaged = wall;
    damaged.indices.back() = 1000;
    CHECK(assets::built_in_cloth(damaged).empty());
}

TEST_CASE("banners: the zone build draws a built-in one once, swaying, whatever the lights") {
    assets::Zone zone;
    zone.from_eqg = true;
    zone.terrain.push_back(banner_wall());
    const auto triangles = [&](const render::ZoneBuild& built) {
        std::size_t n = 0;
        for (const auto& d : built.draws) n += d.index_count / 3;
        return n;
    };
    render::ZoneRenderOptions options;
    SUBCASE("alone") {}
    SUBCASE("with the point lights of multi-pass lighting") {
        options.multipass_lighting = true;
        assets::PointLight light;
        light.position = {0, -10, 40};
        light.color = glm::vec3(1.0f);
        light.radius = 300.0f;
        zone.lights.push_back(light);
    }
    render::ZoneBuild still;
    REQUIRE(render::build_zone(still, zone, options, 64));
    CHECK(triangles(still) == 14);
    zone.terrain[0].cloth = assets::built_in_cloth(zone.terrain[0]);
    render::ZoneBuild moving;
    REQUIRE(render::build_zone(moving, zone, options, 64));
    CHECK(triangles(moving) == 6 + 2 * 4 * 64);
    std::size_t swaying = 0;
    for (const auto& v : moving.vertices) swaying += v.sway().z <= -2.0f;
    CHECK(swaying > 0);
    for (const auto& d : moving.draws)
        if (d.index_count / 3 > 6) CHECK_FALSE(d.multipass);
}

TEST_CASE("banners: without an animation the cloth is the thin upright sheet among the materials") {
    auto model = banner_model();
    const auto expected = std::exchange(model.cloth, {});
    CHECK(assets::cloth_sheet(model) == expected);
    model.cloth = expected;
    CHECK(render::flag_cloth(model));
    model.cloth.clear();

    // A bar's flat end cap is no cloth.
    auto capped = model;
    assets::MeshPart cap;
    cap.first_index = static_cast<std::uint32_t>(capped.indices.size());
    cap.index_count = 3;
    cap.material = 2;
    capped.materials.emplace_back();
    const auto first = static_cast<std::uint32_t>(capped.vertices.size());
    for (const glm::vec3 at : {glm::vec3(26, 0, 30), glm::vec3(27, 0, 30), glm::vec3(26, 0, 31)}) {
        assets::Vertex v;
        v.position = at;
        capped.vertices.push_back(v);
    }
    for (std::uint32_t i = 0; i < 3; ++i) capped.indices.push_back(first + i);
    capped.parts.push_back(cap);
    auto with_cap = expected;
    with_cap.resize(capped.vertices.size(), 0);
    CHECK(assets::cloth_sheet(capped) == with_cap);

    // Nor are the flat things a cloth hangs from: a carved board wider than it, or chains, even taller ones.
    for (const float height : {24.0f, 60.0f}) {
        CAPTURE(height);
        auto held = model;
        const auto at_vertex = static_cast<std::uint32_t>(held.vertices.size());
        assets::MeshPart board;
        board.first_index = static_cast<std::uint32_t>(held.indices.size());
        board.index_count = 6;
        board.material = 2;
        held.materials.emplace_back();
        for (const float z : {31.0f, 31.0f + height})
            for (const float x : {-4.0f, 28.0f}) {
                assets::Vertex v;
                v.position = {x, 0.0f, z};
                held.vertices.push_back(v);
            }
        for (std::uint32_t i : {0u, 1u, 3u, 0u, 3u, 2u}) held.indices.push_back(at_vertex + i);
        held.parts.push_back(board);
        auto with_board = expected;
        with_board.resize(held.vertices.size(), 0);
        CHECK(assets::cloth_sheet(held) == with_board);
        // As wide as the cloth and as thin, it is a part of it.
        for (std::size_t i = at_vertex; i < held.vertices.size(); ++i)
            held.vertices[i].position.x = held.vertices[i].position.x < 0.0f ? 0.0f : 24.0f;
        std::fill(with_board.begin() + at_vertex, with_board.end(), std::uint8_t{1});
        CHECK(assets::cloth_sheet(held) == with_board);
    }

    // By the actor's name.
    for (const char* name : {"KNFLAG101_ACTORDEF", "OBP_DZ_BANNER01.MOD", "OBJ_POSTBANRA.MOD", "PENNANT1_ACTORDEF"}) {
        CAPTURE(name);
        CHECK(assets::named_cloth_sheet(name, model) == expected);
    }
    for (const char* name : {"BANDIT1_ACTORDEF", "SNWBANKTWR200_ACTORDEF", "OBJ_CURTAIN.MOD"}) {
        CAPTURE(name);
        CHECK(assets::named_cloth_sheet(name, model).empty());
    }

    // Nothing but sheets, as the banners held at top and bottom are, or a single material: which holds which is not known.
    auto sheets = model;
    for (std::size_t i = 0; i < 4; ++i) sheets.vertices[i].position.z = i < 2 ? 18.0f : 30.0f;
    CHECK(assets::cloth_sheet(sheets).empty());
    auto one = model;
    one.parts.erase(one.parts.begin());
    CHECK(assets::cloth_sheet(one).empty());
    // No sheet: a thick one.
    auto thick = model;
    thick.vertices[5].position.y = 12.0f;
    CHECK(assets::cloth_sheet(thick).empty());
    auto damaged = model;
    damaged.indices.back() = 1000;
    CHECK(assets::cloth_sheet(damaged).empty());
}

TEST_CASE("West Karana: only the floating willows share an extended generated model") {
    auto zone = zone_with(4, 3);
    zone.name = "qey2hh1";
    const std::string actor = "TREE72_ACTORDEF";
    zone.objects[actor] = quad_model(1);
    auto& tree = zone.draw_objects[actor];
    tree = quad_model(3);
    tree.sway_heights = true;
    for (auto& v : tree.vertices) v.position.z -= 2.0f;
    const glm::vec3 origins[] = {{26, -2369, -3.93589f}, {54, -2460, -3.93589f},
                                 {-1735, -5223, -3.93595f}, {0, 0, -3.93589f}};
    for (std::size_t i = 0; i < zone.placements.size(); ++i) {
        zone.placements[i].actor = actor;
        zone.placements[i].transform[3] = glm::vec4(origins[i], 1);
        CHECK(render::floating_willow(zone.name, actor, origins[i]) == (i < 3));
    }
    CHECK_FALSE(render::floating_willow("northkarana", actor, origins[0]));
    CHECK_FALSE(render::floating_willow(zone.name, "TREE71_ACTORDEF", origins[0]));
    bool split = true;
    SUBCASE("generated trees") {}
    SUBCASE("handmade override") { tree.sway_heights = false; split = false; }
    SUBCASE("EQG zone") { zone.from_eqg = true; split = false; }
    const auto prepared = render::ZoneRenderer::prepare(zone, {}, 16);
    REQUIRE(prepared);
    const auto counts = render::ZoneRenderer::prepared_counts(*prepared);
    CHECK(counts.vertices == (split ? 6 : 4)); // the extended willow shares its top corners with the plain one
    CHECK(counts.instances == 4);
    CHECK(tree.vertices.front().position.z == -2.0f);
}

TEST_CASE("zone vertices: the two buffers hold every field of the prepared vertex between them") {
    render::ZoneGpuVertex v{};
    v.position = {1, 2, 3};
    v.normal = {4, 5};
    v.uv = {6, 7};
    v.color = 8;
    v.uv2 = {9, 10};
    v.color2 = 11;
    v.light_or_sway = {12, 13, 14, 15};
    v.tangent = 16;
    const render::ZonePlaceVertex place(v);
    CHECK(place.position == v.position);
    CHECK(place.uv == v.uv);
    CHECK(place.light_or_sway == v.light_or_sway);
    const render::ZoneShadeVertex shade(v);
    CHECK(shade.normal == v.normal);
    CHECK(shade.color == v.color);
    CHECK(shade.uv2 == v.uv2);
    CHECK(shade.color2 == v.color2);
    CHECK(shade.tangent == v.tangent);
    CHECK(sizeof(place) == 36);
}

TEST_CASE("West Karana: the willow base reaches below the road in local and world space") {
    for (float z : {0.0f, -3.93589f}) {
        std::array<render::ZoneGpuVertex, 4> vertices{};
        vertices[0].position = {1, 2, z - 1.6f};
        vertices[1].position = {2, 3, z - 3.35f};
        vertices[2].position = {3, 4, z + 10};
        vertices[3].position = {4, 5, z - 12};
        render::extend_willow_base(vertices, z);
        CHECK(vertices[0].position == glm::vec3(1, 2, z - 11));
        CHECK(vertices[1].position == glm::vec3(2, 3, z - 11));
        CHECK(vertices[2].position == glm::vec3(3, 4, z + 10));
        CHECK(vertices[3].position == glm::vec3(4, 5, z - 12));
    }
}

TEST_CASE("zone models: a replacement mesh is stored once and drawn at each placement") {
    const auto prepared = render::ZoneRenderer::prepare(zone_with(5, 3), {}, 16);
    REQUIRE(prepared);
    const auto n = render::ZoneRenderer::prepared_counts(*prepared);
    CHECK(n.vertices == 4); // the three levels' corners hold the same bytes (first_equal_vertex)
    CHECK(n.indices == 18);
    CHECK(n.instances == 5);
    CHECK(n.triangles == 30); // each level's two triangles at each of the five
    CHECK(n.chunks == 15);    // a chunk for each level at each placement
}

TEST_CASE("zone models: nearby glass placements keep independent sort ranges") {
    auto zone = zone_with(2, 1);
    zone.draw_objects.clear();
    zone.placements.back().transform[3].x = 2;
    auto& material = zone.objects.at("TREE_ACTORDEF").materials.front();
    material.blend = assets::BlendMode::Transparent50;
    std::size_t chunks = 2;
    SUBCASE("ordinary glass") {}
    SUBCASE("EQG alpha") { material.eqg_shader = assets::EqgShader::Alpha; }
    SUBCASE("additive") { material.blend = assets::BlendMode::Additive; chunks = 1; }
    SUBCASE("water") { material.eqg_shader = assets::EqgShader::Water; chunks = 1; }
    SUBCASE("cutout") { material.blend = assets::BlendMode::Masked; chunks = 1; }
    const auto prepared = render::ZoneRenderer::prepare(zone, {}, 16);
    REQUIRE(prepared);
    const auto counts = render::ZoneRenderer::prepared_counts(*prepared);
    CHECK(counts.triangles == 4);
    CHECK(counts.chunks == chunks);
}

namespace {

// The quad with a vertex of its own at every triangle corner, as Smooth Ground makes them.
assets::Zone zone_with_split_quad(assets::BlendMode blend) {
    auto zone = zone_with(1, 1);
    auto& mesh = zone.draw_objects.at("TREE_ACTORDEF");
    const auto shared = mesh.vertices;
    const auto corners = mesh.indices;
    mesh.vertices.clear();
    mesh.indices.clear();
    for (const auto corner : corners) {
        mesh.indices.push_back(static_cast<std::uint32_t>(mesh.vertices.size()));
        auto v = shared[corner];
        v.uv = {v.position.x, v.position.z / 5.0f};
        mesh.vertices.push_back(v);
    }
    mesh.materials.front().blend = blend;
    zone.objects.at("TREE_ACTORDEF") = mesh;
    zone.placements.front().vertex_colors.assign(mesh.vertices.size(), 0xff808080u);
    return zone;
}

} // namespace

TEST_CASE("zone vertices: equal corners are stored once, but not those of a sorted alpha draw") {
    auto blend = assets::BlendMode::Opaque;
    std::size_t vertices = 4;
    SUBCASE("solid") {}
    SUBCASE("glass") {
        blend = assets::BlendMode::Transparent50;
        vertices = 6;
    }
    const auto prepared = render::ZoneRenderer::prepare(zone_with_split_quad(blend), {}, 16);
    REQUIRE(prepared);
    const auto counts = render::ZoneRenderer::prepared_counts(*prepared);
    CHECK(counts.vertices == vertices);
    CHECK(counts.triangles == 2);
}

TEST_CASE("zone build: the same vertices, indices and chunks on one thread and on many") {
    // Hills in three materials over several blocks, with Smooth Ground's levels and a wall among them; trees drawn
    // instanced and glass that keeps its order.
    auto zone = zone_with(6, 3);
    for (int m = 0; m < 5; ++m) {
        constexpr int kSide = 12;
        const auto n = static_cast<std::uint32_t>(kSide + 1);
        assets::Mesh hill;
        hill.materials.push_back(quad_model(1).materials.front());
        hill.materials.front().frames = {"ground" + std::to_string(m % 3) + ".dds"};
        for (int y = 0; y <= kSide; ++y)
            for (int x = 0; x <= kSide; ++x) {
                assets::Vertex v;
                const float height = 12.0f * std::sin(static_cast<float>(x + m)) * std::cos(static_cast<float>(y) * 0.7f);
                v.position = {static_cast<float>(x + m * kSide) * 25.0f, static_cast<float>(y) * 25.0f, height};
                v.normal = {0, 0, 1};
                v.uv = {static_cast<float>(x), static_cast<float>(y)};
                hill.vertices.push_back(v);
            }
        for (std::uint32_t y = 0; y + 1 < n; ++y)
            for (std::uint32_t x = 0; x + 1 < n; ++x) {
                const std::uint32_t at = y * n + x;
                for (const std::uint32_t i : {at, at + 1, at + n + 1, at, at + n + 1, at + n}) hill.indices.push_back(i);
            }
        const auto wall = static_cast<std::uint32_t>(hill.vertices.size());
        for (auto v : quad_model(1).vertices) {
            v.position = v.position * 40.0f + glm::vec3(static_cast<float>(m * kSide) * 25.0f, 90.0f, 0.0f);
            hill.vertices.push_back(v);
        }
        for (const std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) hill.indices.push_back(wall + i);
        assets::MeshPart part;
        part.index_count = static_cast<std::uint32_t>(hill.indices.size());
        hill.parts.push_back(part);
        zone.terrain.push_back(hill);
    }
    zone.objects["GLASS_ACTORDEF"] = quad_model(1);
    zone.objects["GLASS_ACTORDEF"].materials.front().blend = assets::BlendMode::Transparent50;
    // A placed object in a hill's material: triangles without levels behind the ground's.
    zone.objects["ROCK_ACTORDEF"] = quad_model(1);
    zone.objects["ROCK_ACTORDEF"].materials.front().frames = {"ground1.dds"};
    for (int i = 0; i < 8; ++i) {
        assets::Placement p = zone.placements[static_cast<std::size_t>(i % 4)];
        p.actor = i < 4 ? "GLASS_ACTORDEF" : "ROCK_ACTORDEF";
        p.transform[3].y = 50.0f;
        zone.placements.push_back(p);
    }
    REQUIRE(assets::refine_ground(zone).triangles > 0);
    render::ZoneRenderOptions options;
    options.threads = 1;
    render::ZoneBuild one, many;
    REQUIRE(render::build_zone(one, zone, options, 64));
    options.threads = 4;
    REQUIRE(render::build_zone(many, zone, options, 64));

    REQUIRE(one.vertices.size() == many.vertices.size());
    CHECK(std::memcmp(one.vertices.data(), many.vertices.data(), one.vertices.size() * sizeof(one.vertices[0])) == 0);
    CHECK(one.indices == many.indices);
    CHECK(one.triangles == many.triangles);
    CHECK(one.draw_chunks == many.draw_chunks);
    CHECK_FALSE(one.ground_cells.empty());
    REQUIRE(one.draws.size() == many.draws.size());
    CHECK(one.draws.size() >= 5);
    for (std::size_t i = 0; i < one.draws.size(); ++i) {
        CHECK(one.draws[i].first_chunk == many.draws[i].first_chunk);
        CHECK(one.draws[i].chunk_count == many.draws[i].chunk_count);
        CHECK(one.draws[i].box_min == many.draws[i].box_min);
        CHECK(one.draws[i].box_max == many.draws[i].box_max);
    }
    REQUIRE(one.chunks.size() == many.chunks.size());
    std::uint32_t next = 0; // the draws' chunks follow each other in the draws' order
    for (const auto& d : many.draws) {
        CHECK(d.first_chunk == next);
        next += d.chunk_count;
    }
    bool levels = false;
    for (std::size_t i = 0; i < one.chunks.size(); ++i) {
        const auto &a = one.chunks[i], &b = many.chunks[i];
        CHECK(a.draw == b.draw);
        CHECK(a.first_index == b.first_index);
        CHECK(a.index_count == b.index_count);
        CHECK(a.instance == b.instance);
        CHECK(a.instance_count == b.instance_count);
        CHECK(a.sways == b.sways);
        CHECK(a.cell == b.cell);
        CHECK(a.box_min == b.box_min);
        CHECK(a.box_max == b.box_max);
        for (std::size_t l = 0; l < a.coarse.size(); ++l) {
            CHECK(a.coarse[l].first == b.coarse[l].first);
            CHECK(a.coarse[l].count == b.coarse[l].count);
            levels |= a.coarse[l].count > 0 && a.coarse[l].first != a.first_index;
        }
    }
    CHECK(levels);
}

TEST_CASE("first_equal_vertex: the lowest vertex with the same bytes, apart in any one field") {
    using render::ZoneGpuVertex;
    const auto first = [](const ZoneGpuVertex& third) {
        const std::vector<ZoneGpuVertex> vertices{ZoneGpuVertex{}, [] {
                                                      ZoneGpuVertex v{};
                                                      v.position.x = 100.0f;
                                                      return v;
                                                  }(), third};
        return render::first_equal_vertex(vertices);
    };
    CHECK(first(ZoneGpuVertex{}) == std::vector<std::uint32_t>{0, 1, 0});
    const std::vector<void (*)(ZoneGpuVertex&)> changes{
        [](ZoneGpuVertex& v) { v.position.y = 1.0f; },    [](ZoneGpuVertex& v) { v.normal.x = 1; },
        [](ZoneGpuVertex& v) { v.uv.x = 1.0f; },          [](ZoneGpuVertex& v) { v.color = 1; },
        [](ZoneGpuVertex& v) { v.uv2.x = 1.0f; },         [](ZoneGpuVertex& v) { v.color2 = 1; },
        [](ZoneGpuVertex& v) { v.light_or_sway.x = 1.0f; }, [](ZoneGpuVertex& v) { v.tangent = 1; },
        [](ZoneGpuVertex& v) { v.position.x = -0.0f; },
    };
    for (std::size_t i = 0; i < changes.size(); ++i) {
        INFO("change " << i);
        ZoneGpuVertex v{};
        changes[i](v);
        CHECK(first(v) == std::vector<std::uint32_t>{0, 1, 2});
    }
    CHECK(render::first_equal_vertex({}).empty());
}

TEST_CASE("optimize_opaque_ranges: the same order as one thread makes, and only inside the ranges") {
    using namespace hailstone::render;
    constexpr std::uint32_t kSide = 40, kGrids = 24;
    std::vector<std::uint32_t> indices;
    std::vector<IndexRange> ranges;
    for (std::uint32_t g = 0; g < kGrids; ++g) {
        // Grids of different sizes, triangles column after column, with a gap between them that no range holds.
        const std::uint32_t side = 4 + g * (kSide - 4) / kGrids, base = g * kSide * kSide;
        const auto first = static_cast<std::uint32_t>(indices.size());
        for (std::uint32_t x = 0; x + 1 < side; ++x)
            for (std::uint32_t y = 0; y + 1 < side; ++y) {
                const std::uint32_t a = base + y * side + x;
                for (std::uint32_t i : {a, a + 1, a + side, a + side, a + 1, a + side + 1}) indices.push_back(i);
            }
        ranges.push_back({first, static_cast<std::uint32_t>(indices.size()) - first});
        for (std::uint32_t i : {base + 2u, base + 1u, base}) indices.push_back(i);
    }
    auto expected = indices;
    ZoneVertexOrder order(kGrids * kSide * kSide);
    for (const auto& r : ranges) order.optimize_opaque(std::span(expected).subspan(r.first, r.count));
    REQUIRE(expected != indices);
    optimize_opaque_ranges(indices, ranges, kGrids * kSide * kSide);
    CHECK(indices == expected);
}

TEST_CASE("first_equal_vertex: many vertices over every share keep the lowest of each") {
    using namespace hailstone::render;
    constexpr std::uint32_t kDistinct = 70001, kCount = kDistinct * 3;
    std::vector<ZoneGpuVertex> vertices(kCount);
    for (std::uint32_t i = 0; i < kCount; ++i) vertices[i].color = i % kDistinct;
    const auto first = first_equal_vertex(vertices);
    REQUIRE(first.size() == kCount);
    std::size_t wrong = 0;
    for (std::uint32_t i = 0; i < kCount; ++i) wrong += first[i] != i % kDistinct;
    CHECK(wrong == 0);
}

TEST_CASE("first_equal_vertex: welded and reordered, every triangle keeps its three vertices' data") {
    using namespace hailstone::render;
    // A strip of 64 quads with a vertex of its own at every triangle corner.
    std::vector<ZoneGpuVertex> vertices;
    std::vector<std::uint32_t> indices;
    for (std::uint32_t q = 0; q < 64; ++q)
        for (const std::uint32_t corner : {0u, 1u, 3u, 0u, 3u, 2u}) {
            ZoneGpuVertex v{};
            v.position = {static_cast<float>(q + corner % 2), static_cast<float>(corner / 2), 0.0f};
            v.uv = {v.position.x, v.position.y};
            indices.push_back(static_cast<std::uint32_t>(vertices.size()));
            vertices.push_back(v);
        }
    const auto triangles = [&] {
        std::vector<std::array<std::array<float, 5>, 3>> result(indices.size() / 3);
        for (std::size_t i = 0; i < indices.size(); ++i) {
            const ZoneGpuVertex& v = vertices.at(indices[i]);
            result[i / 3][i % 3] = {v.position.x, v.position.y, v.position.z, v.uv.x, v.uv.y};
        }
        for (auto& triangle : result) std::sort(triangle.begin(), triangle.end());
        std::sort(result.begin(), result.end());
        return result;
    };
    const auto before = triangles();
    const auto first = first_equal_vertex(vertices);
    for (auto& index : indices) index = first[index];
    ZoneVertexOrder order(vertices.size());
    order.optimize_opaque(indices);
    order.optimize_fetch(vertices, indices);
    CHECK(vertices.size() == 130); // two rows of 65 corners
    CHECK(triangles() == before);
}

TEST_CASE("ground levels: each level of a block holds that block's triangles, one level end to end") {
    // Two quads of terrain in two blocks, with coarser levels of the same triangles, beside a placed object.
    auto zone = zone_with(1, 1);
    assets::Mesh ground;
    assets::Material grass;
    grass.name = "grass";
    grass.frames = {"grass.dds"};
    ground.materials.push_back(grass);
    for (const float x : {0.0f, 130.0f}) {
        const auto base = static_cast<std::uint32_t>(ground.vertices.size());
        for (glm::vec3 p : {glm::vec3(x, 0, 0), glm::vec3(x + 10, 0, 0), glm::vec3(x + 10, 10, 0), glm::vec3(x, 10, 0)}) {
            assets::Vertex v;
            v.position = p;
            v.normal = {0, 0, 1};
            ground.vertices.push_back(v);
        }
        for (std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) ground.indices.push_back(base + i);
    }
    assets::MeshPart part;
    part.index_count = static_cast<std::uint32_t>(ground.indices.size());
    ground.parts.push_back(part);
    zone.terrain = {ground};
    zone.draw_terrain = {ground};
    zone.draw_terrain_source = {{0, 1, 2, 3}};
    zone.draw_terrain_levels.resize(1);
    for (auto& level : zone.draw_terrain_levels[0]) level = {ground.indices, {0, 1, 2, 3}, ground.parts};
    zone.draw_terrain_error = {std::vector<std::array<float, 2>>(4, {0.2f, 0.9f})};

    const auto prepared = render::ZoneRenderer::prepare(zone, {}, 16);
    REQUIRE(prepared);
    const auto built = render::ZoneRenderer::prepared_ground(*prepared);
    CHECK(built.blocks == 2);
    REQUIRE(built.block.size() == built.ranges.size());
    std::vector<std::size_t> ground_chunks;
    std::size_t others = 0;
    for (std::size_t i = 0; i < built.block.size(); ++i) {
        const auto& ranges = built.ranges[i];
        if (built.block[i] == render::kNoGroundCell) {
            ++others;
            for (const auto& range : ranges) {
                CHECK(range.first == ranges[0].first);
                CHECK(range.count == ranges[0].count);
            }
            continue;
        }
        ground_chunks.push_back(i);
        const bool far = built.positions.at(built.indices.at(ranges[0].first)).x >= 128.0f;
        for (const auto& range : ranges) {
            CHECK(range.count == 6);
            for (std::uint32_t k = 0; k < range.count; ++k)
                CHECK((built.positions.at(built.indices.at(range.first + k)).x >= 128.0f) == far);
        }
    }
    CHECK(others > 0);
    REQUIRE(ground_chunks.size() == 2);
    for (std::size_t level = 0; level < 3; ++level) {
        const auto& a = built.ranges[ground_chunks[0]][level];
        CHECK(built.ranges[ground_chunks[1]][level].first == a.first + a.count);
    }
    CHECK(built.ranges[ground_chunks[0]][1].first != built.ranges[ground_chunks[0]][0].first);
}

TEST_CASE("heightmap duplicate scenery only drops exact static opaque copies from rendering") {
    assets::Zone zone;
    zone.from_eqg = true;
    zone.terrain.emplace_back().heightmap_terrain = true;
    auto& mesh = zone.objects["WALL"];
    mesh = quad_model(1);
    auto& m = mesh.materials[0];
    for (int i = 0; i < 2; ++i) zone.placements.emplace_back().actor = "WALL";
    std::size_t expected = 4;
    SUBCASE("identical") { expected = 2; }
    SUBCASE("nearby") { zone.placements[1].transform[3].x = 0.000001f; }
    SUBCASE("rotated") { zone.placements[1].transform[0].x = -1.0f; }
    SUBCASE("outside heightmaps") { zone.terrain[0].heightmap_terrain = false; }
    SUBCASE("different model") {
        zone.objects["FENCE"] = mesh;
        zone.placements[1].actor = "FENCE";
    }
    SUBCASE("baked colors") { zone.placements[1].vertex_colors.assign(4, 0xffffffffu); }
    SUBCASE("replacement model") { zone.draw_objects["WALL"] = mesh; }
    SUBCASE("blended") { m.blend = assets::BlendMode::Transparent50; }
    SUBCASE("additive") { m.eqg_shader = assets::EqgShader::AddAlpha; }
    SUBCASE("masked") { m.blend = assets::BlendMode::Masked; }
    SUBCASE("animated") { m.frames.push_back("bark2.dds"); }
    SUBCASE("sway") { mesh.sway_heights = true; }
    for (bool enabled : {false, true}) {
        render::ZoneRenderOptions options;
        options.instance_static_props = enabled;
        auto prepared = render::ZoneRenderer::prepare(zone, options, 8);
        REQUIRE(prepared);
        CHECK(render::ZoneRenderer::prepared_counts(*prepared).triangles == expected);
        CHECK(zone.placements.size() == 2);
    }
}

TEST_CASE("static props share large meshes with identical vertex light and keep their cover") {
    using render::ZoneRenderer;
    assets::Zone zone;
    auto& mesh = zone.objects["WALL"];
    const auto quad = quad_model(1);
    mesh.materials = quad.materials;
    // Four large panels in two pairs. Each pair fits in one culling box.
    for (std::uint32_t row = 0; row < 192; ++row) {
        for (auto v : quad.vertices) {
            v.position.y += static_cast<float>(row) * 0.25f;
            mesh.vertices.push_back(v);
        }
        for (const auto index : quad.indices) mesh.indices.push_back(index + row * 4);
    }
    mesh.parts.push_back({0, static_cast<std::uint32_t>(mesh.indices.size()), 0, true});
    for (float x : {0.0f, 24.0f, 300.0f, 324.0f}) {
        auto& p = zone.placements.emplace_back();
        p.actor = "WALL";
        p.transform = glm::translate(glm::mat4(1.0f), glm::vec3(x, 0, 0));
        p.vertex_colors.assign(mesh.vertices.size(), 0xffaaaaaau);
        p.vertex_colors[0] = 0xff888888u;
    }
    bool share = false;
    SUBCASE("shared with the full per-vertex gradient") { share = true; }
    SUBCASE("no baked light") {
        for (auto& p : zone.placements) p.vertex_colors.clear();
        share = true;
    }
    SUBCASE("repeated heightmap placement keeps only the four distinct instances") {
        zone.from_eqg = true;
        zone.terrain.emplace_back().heightmap_terrain = true;
        for (auto& p : zone.placements) p.vertex_colors.clear();
        zone.placements.push_back(zone.placements.front());
        share = true;
    }
    SUBCASE("masked parts stay out of the cover map") {
        mesh.materials[0].blend = assets::BlendMode::Masked;
        share = true;
    }
    SUBCASE("a plant keeps its wind") {
        mesh.materials[0].blend = assets::BlendMode::Masked;
        mesh.materials[0].name = "greenleaf";
    }
    SUBCASE("the same average with a different gradient") {
        auto& colors = zone.placements.back().vertex_colors;
        std::swap(colors[0], colors[1]);
    }
    SUBCASE("incomplete lighting") { zone.placements.front().vertex_colors.pop_back(); }
    SUBCASE("a missing WLD normal falls back to world up even on a tilted placement") {
        zone.placements.front().transform = glm::rotate(glm::mat4(1.0f), 0.4f, glm::vec3(1, 0, 0));
        mesh.vertices.front().normal = glm::vec3(0.0f);
    }
    SUBCASE("different scaling along each axis") { zone.placements.front().transform[0].x = 2; }
    SUBCASE("blending order matters") { mesh.materials[0].blend = assets::BlendMode::Transparent50; }
    SUBCASE("animated texture") { mesh.materials[0].frames.push_back("next.dds"); }
    SUBCASE("too few copies") { zone.placements.pop_back(); }
    SUBCASE("too little geometry") {
        mesh = quad;
        for (auto& p : zone.placements) p.vertex_colors.clear();
    }
    render::ZoneRenderOptions options;
    options.instance_static_props = false;
    const auto expanded = ZoneRenderer::prepare(zone, options, 16);
    const auto grouped = ZoneRenderer::prepare(zone, {}, 16);
    REQUIRE(expanded);
    REQUIRE(grouped);
    const auto n = ZoneRenderer::prepared_counts(*grouped);
    CHECK(n.instances == (share ? 4u : 0u)); // four distinct placements in all shared cases
    CHECK(n.vertices == mesh.vertices.size() * (share ? 1u : zone.placements.size()));
    CHECK(n.triangles == ZoneRenderer::prepared_counts(*expanded).triangles);
    CHECK(ZoneRenderer::prepared_cover_triangles(*grouped) == ZoneRenderer::prepared_cover_triangles(*expanded));
    if (share) {
        CHECK(n.chunks == 2);
        CHECK(ZoneRenderer::prepared_bytes(*grouped) < ZoneRenderer::prepared_bytes(*expanded));
        CHECK(ZoneRenderer::prepared_cover_triangles(*grouped) ==
              (mesh.materials[0].blend == assets::BlendMode::Masked ? 0u : n.triangles));
    }
}

TEST_CASE("zone background: WLD detail blends require sky before the opaque group") {
    assets::Zone zone;
    zone.terrain.push_back(quad_model(1));
    auto prepare = [&](bool expected, const render::ZoneRenderOptions& options = {}) {
        const auto p = render::ZoneRenderer::prepare(zone, options, 16);
        REQUIRE(p);
        CHECK(render::ZoneRenderer::prepared_blends_background(*p) == expected);
    };
    prepare(false);
    auto& material = zone.terrain.front().materials.front();
    material.detail_layers.push_back({"detail.dds", 1.0f});
    prepare(true);
    render::ZoneRenderOptions without_details;
    without_details.details = false;
    prepare(false, without_details);
    material.blend = assets::BlendMode::Masked;
    prepare(true); // the base may leave depth clear, so testing the detail's depth alone is unsafe
    material.detail_layers.clear();
    material.blend = assets::BlendMode::Transparent25;
    prepare(false); // ordinary translucency is already outside the opaque group
}

TEST_CASE("zone models: coverage maps stay with their own materials and water skips unused cubes") {
    // A 2 by 2 opaque, uncompressed TGA. The prepared size counts uploaded texture levels.
    ByteWriter image;
    image.zeros(2);
    image.le<std::uint8_t>(2);
    image.zeros(9);
    image.le<std::uint16_t>(2);
    image.le<std::uint16_t>(2);
    image.le<std::uint8_t>(24);
    image.le<std::uint8_t>(0);
    image.zeros(12);
    assets::Zone zone;
    zone.generated_files["first.tga"] = image.take();
    zone.generated_files["second.tga"] = zone.generated_files.at("first.tga");
    zone.terrain = {quad_model(1), quad_model(1)};
    auto bytes = [&] {
        const auto p = render::ZoneRenderer::prepare(zone, {}, 16);
        REQUIRE(p);
        return render::ZoneRenderer::prepared_bytes(*p);
    };
    const auto base = bytes();
    auto& first = zone.terrain[0].materials[0];
    auto& second = zone.terrain[1].materials[0];
    first.effect.coverage_map = "missing.tga";
    CHECK(bytes() == base);
    first.effect.coverage_map = second.effect.coverage_map = "first.tga";
    const auto shared = bytes();
    CHECK(shared > base);
    second.effect.coverage_map = "second.tga";
    CHECK(bytes() == shared + (shared - base));
    using namespace render::zone_surface;
    CHECK(view_surface_flags(kMplCoverage | kNormalMap, true) == kNormalMap);
    CHECK(view_surface_flags(kMplCoverage, false) == kMplCoverage);
    first.effect = second.effect = {};
    first.eqg_shader = second.eqg_shader = assets::EqgShader::Water;
    first.effect.textures = {"first.tga", "second.tga"};
    const auto water = bytes();
    first.effect.textures[1].clear();
    CHECK(bytes() == water);
}

TEST_CASE("only native terrain uses rotated detail sampling") {
    assets::Zone zone;
    zone.terrain.push_back(quad_model(1));
    auto& m = zone.terrain[0].materials[0];
    m.eqg_shader = assets::EqgShader::TerrainTile;
    m.effect.detail_scale.w = 2.0f;
    SUBCASE("stock") { zone.from_eqg = true; }
    SUBCASE("native") { zone.native_world = true; }
    render::ZoneBuild built;
    REQUIRE(render::build_zone(built, zone, {}, 8));
    REQUIRE(built.draws.size() == 1);
    CHECK(built.draws.front().extra.w == (zone.native_world ? -2.0f : 2.0f));
}

TEST_CASE("terrain masks use data slots only when blending details") {
    assets::Zone zone;
    zone.terrain.push_back(quad_model(1));
    auto& m = zone.terrain[0].materials[0];
    m.eqg_shader = assets::EqgShader::TerrainTile;
    m.effect.textures = {"missing.dds"};
    for (int layers : {0, 1}) {
        m.effect.detail_scale.w = static_cast<float>(layers);
        const auto p = render::ZoneRenderer::prepare(zone, {}, 8);
        REQUIRE(p);
        CHECK(render::ZoneRenderer::prepared_counts(*p).absent == 1); // only the color map is requested
    }
    // A color map and a weight map with the same name still need different mip filtering.
    m.effect.textures[0] = m.frames[0];
    for (int layers : {2, 3}) {
        m.effect.detail_scale.w = static_cast<float>(layers);
        const auto p = render::ZoneRenderer::prepare(zone, {}, 8);
        REQUIRE(p);
        CHECK(render::ZoneRenderer::prepared_counts(*p).absent == 2);
    }
}

TEST_CASE("zone models: a generated tree sways by its branches' heights, or stands still, and never flutters") {
    // The game's tree: one level. A generated one: levels of detail. Both 100 units high.
    const render::PlantSway game = render::plant_sway(quad_model(1), 100.0f);
    CHECK(game.bend == doctest::Approx(3.0f));
    CHECK(game.flutter == doctest::Approx(0.35f));
    const render::PlantSway still = render::plant_sway(quad_model(3), 100.0f);
    CHECK(still.bend == 0.0f);
    CHECK(still.flutter == 0.0f);
    assets::Mesh swaying = quad_model(3);
    swaying.sway_heights = true;
    const render::PlantSway branches = render::plant_sway(swaying, 100.0f);
    CHECK(branches.bend == doctest::Approx(3.0f));
    CHECK(branches.flutter == 0.0f);
}

TEST_CASE("zone texture layouts: one bound for every zone, so the pipeline cache serves the next zone's pipelines") {
    using hailstone::render::kZoneTextureBound;
    using hailstone::render::zone_texture_layout_count;
    // Zones of different sizes share the layout (qeynos2 201 textures, qey2hh1 199).
    CHECK(zone_texture_layout_count(201, 8388590) == kZoneTextureBound);
    CHECK(zone_texture_layout_count(199, 8388590) == kZoneTextureBound);
    CHECK(zone_texture_layout_count(0, 8388590) == kZoneTextureBound);
    // A device with smaller arrays bounds it.
    CHECK(zone_texture_layout_count(100, 4096) == 4096u);
    // A zone past the bound keeps its own count; an unknown limit still gives a usable layout.
    CHECK(zone_texture_layout_count(70000, 8388590) == 70000u);
    CHECK(zone_texture_layout_count(0, 0) == 1u);
}

TEST_CASE("zone vertex fetch order drops unused vertices and keeps shadow copies and blended order") {
    using namespace hailstone::render;
    std::vector<ZoneGpuVertex> vertices(5);
    for (std::uint32_t i = 0; i < vertices.size(); ++i) vertices[i].color = i;
    vertices[3].light_or_sway = {12345.625f, -3000.25f, 0.0f, -1.0f};
    vertices[3].uv2 = {-8000.125f, 4111.25f};
    vertices[0].light_or_sway.x = 513.0f;
    vertices[2].light_or_sway = {-30.5f, 99.0f, 0.25f, 0.0f};
    vertices[1].light_or_sway = {0.0f, 0.0f, 0.0f, 0.125f};
    std::vector<std::uint32_t> indices{3, 0, 2, 1, 2, 0, 3, 0, 2};
    const auto original = indices;
    ZoneVertexOrder(vertices.size()).optimize_fetch(vertices, indices);
    REQUIRE(vertices.size() == 4);
    CHECK(indices == std::vector<std::uint32_t>{0, 1, 2, 3, 2, 1, 0, 1, 2});
    for (std::size_t i = 0; i < indices.size(); ++i) CHECK(vertices.at(indices[i]).color == original[i]);
    CHECK(vertices[0].light_or_sway == glm::vec4(12345.625f, -3000.25f, 0.0f, -1.0f));
    CHECK(vertices[0].uv2 == glm::vec2(-8000.125f, 4111.25f));
    CHECK(vertices[1].light_or_sway == glm::vec4(513, 0, 0, -1));
    CHECK(vertices[1].sway() == glm::vec4(0));
    CHECK(vertices[2].sway() == glm::vec4(-30.5f, 99.0f, 0.25f, 0.0f));
    CHECK(vertices[3].sway() == glm::vec4(0.0f, 0.0f, 0.0f, 0.125f));
    ZoneVertexOrder(vertices.size()).optimize_fetch(vertices, {});
    CHECK(vertices.empty());
}

TEST_CASE("zone vertex normals retain both hemispheres and axes in four bytes") {
    render::ZoneGpuVertex vertex{};
    vertex.set_normal(glm::vec3(0));
    CHECK(vertex.unpack_normal() == glm::vec3(0, 0, 1));
    for (int x = -4; x <= 4; ++x)
        for (int y = -4; y <= 4; ++y)
            for (int z = -4; z <= 4; ++z) {
                if (!x && !y && !z) continue;
                const auto n = glm::normalize(glm::vec3(x, y, z));
                vertex.set_normal(n);
                CHECK(glm::distance(vertex.unpack_normal(), n) < 0.00008f);
            }
}

TEST_CASE("opaque zone cache ordering keeps each chunk's triangles and winding with sparse vertex numbers") {
    using namespace hailstone::render;
    std::vector<ZoneGpuVertex> vertices(2001);
    for (std::uint32_t i = 0; i < vertices.size(); ++i) vertices[i].color = i;
    std::vector<std::uint32_t> indices;
    for (const auto base : {0u, 1u})
        for (std::uint32_t i = 0; i < 64; ++i) {
            const auto edge = base + ((i * 17) % 64) * 30;
            indices.insert(indices.end(), {base, edge + 10, edge + 40});
        }
    auto triangles = [](std::span<const std::uint32_t> chunk) {
        std::vector<std::array<std::uint32_t, 3>> result;
        for (std::size_t i = 0; i < chunk.size(); i += 3)
            result.push_back({chunk[i], chunk[i + 1], chunk[i + 2]});
        std::sort(result.begin(), result.end());
        return result;
    };
    ZoneVertexOrder order(vertices.size());
    const auto before = indices;
    for (const auto start : {0u, 192u}) {
        auto chunk = std::span(indices).subspan(start, 192);
        order.optimize_opaque(chunk);
        CHECK(triangles(chunk) == triangles(std::span(before).subspan(start, 192)));
    }
    CHECK(indices != before);
    const auto reordered = indices;
    order.optimize_fetch(vertices, indices);
    for (std::size_t i = 0; i < indices.size(); ++i) CHECK(vertices.at(indices[i]).color == reordered[i]);
}

TEST_CASE("classic canopy layers only masked leaves and preserves their placement colour sources") {
    auto zone = zone_with(1, 1);
    zone.draw_objects.clear();
    auto& tree = zone.objects.at("TREE_ACTORDEF");
    auto leaves = tree.materials.front();
    leaves.frames = {"leaves.bmp"};
    leaves.blend = assets::BlendMode::Masked;
    tree.materials.push_back(leaves);
    for (int side = 0; side < 2; ++side) {
        auto part = tree.parts.front();
        part.material = 1;
        part.first_index = 6;
        part.index_count = 12;
        if (!side) tree.parts.push_back(part);
        for (auto v : quad_model(1).vertices) {
            const float x = 6.f * v.position.x - 3.f;
            v.position = {side ? x : 0.f, side ? 0.f : x, 4.f + v.position.z};
            v.uv = {x, v.position.z};
            tree.vertices.push_back(v);
        }
        for (auto i : {0u, 1u, 2u, 0u, 2u, 3u}) tree.indices.push_back((side ? 8u : 4u) + i);
    }
    zone.placements.front().vertex_colors.resize(12, 0xff8090a0u);
    SUBCASE("the second layer uses the existing plant and material paths") {
        const auto result = render::classic_canopy(tree);
        REQUIRE(result.sources.size() == 8);
        REQUIRE(result.mesh.vertices.size() == 20);
        CHECK(result.mesh.indices.size() == 30);
        CHECK(result.mesh.vertices.front().normal == tree.vertices.front().normal);
        for (std::size_t j = 0; j < result.sources.size(); ++j) {
            const auto& v = result.mesh.vertices[12 + j];
            REQUIRE(result.sources[j] == 4 + j);
            CHECK(v.uv == tree.vertices[result.sources[j]].uv);
            CHECK(glm::length(v.normal) == doctest::Approx(1.f));
            CHECK(glm::length(glm::vec2(v.position)) < 3.f);
            CHECK(v.position.z > 4.f);
            CHECK(v.position.z < 9.f);
        }
        auto triangles = [&](bool enabled) {
            render::ZoneRenderOptions options;
            options.classic_canopy = enabled;
            const auto built = render::ZoneRenderer::prepare(zone, options, 16);
            REQUIRE(built);
            return render::ZoneRenderer::prepared_counts(*built).triangles;
        };
        CHECK(triangles(false) == 6);
        CHECK(triangles(true) == 10);
        CHECK(tree.indices.size() == 18);
        zone.from_eqg = true;
        CHECK(triangles(true) == 6);
    }
    SUBCASE("reject unsupported geometry") {
        SUBCASE("shared bark vertex") { tree.indices[6] = 0; }
        SUBCASE("bad vertex") { tree.indices[6] = 99; }
        SUBCASE("animated texture") { tree.materials.back().frames.push_back("other.bmp"); }
        SUBCASE("generated tree") { tree.sway_heights = true; }
        SUBCASE("no bark") { tree.materials.front().frames = {"pot.bmp"}; }
        CHECK(render::classic_canopy(tree).sources.empty());
    }
}

TEST_CASE("classic ground preserves painted paths and skips unrelated surfaces") {
    using namespace render::zone_surface;
    CHECK(ground_flags("SGRASS.BMP") == kClassicGround);
    CHECK(ground_flags("drymud1.bmp") == kClassicGround);
    CHECK(ground_flags("SPATH45.bmp") == (kClassicGround | kPaintedPath));
    CHECK(ground_flags("XGrassDirt2.bmp") == (kClassicGround | kPaintedPath));
    CHECK(ground_flags("dirtfloor.bmp") == 0);
    CHECK(ground_flags("grasswall.bmp") == 0);
    CHECK(ground_flags("coble3.bmp") == 0);
}

TEST_CASE("classic ground contacts encode placed feet and keep the largest contact per cell") {
    auto zone = zone_with(1, 1);
    zone.draw_objects.clear();
    zone.bounds_min = {-16, -16, -10};
    zone.bounds_max = {16, 16, 30};
    zone.placements.front().transform[3] = {4, 8, 0, 1};
    SUBCASE("tree contact with cell offset, height and reach") {
        const auto image = render::ground_contacts(zone);
        REQUIRE(image.width == 2);
        REQUIRE(image.height == 2);
        REQUIRE(image.mips.size() == 1);
        const auto& data = image.mips.front();
        REQUIRE(data.size() == 16);
        CHECK(data[3] == std::byte{0});
        CHECK(data[12] == std::byte{64});
        CHECK(data[13] == std::byte{128});
        CHECK(data[14] == std::byte{64});
        CHECK(data[15] == std::byte{115});
    }
    SUBCASE("a larger rock wins in either order") {
        auto rock = zone.placements.front();
        rock.actor = "ROCK1";
        rock.transform[0].x = 2.f;
        zone.objects[rock.actor] = quad_model(1);
        zone.objects[rock.actor].materials.front().frames = {"stone.bmp"};
        zone.placements.push_back(rock);
        const auto image = render::ground_contacts(zone);
        REQUIRE(image.mips.size() == 1);
        CHECK(image.mips[0][15] == std::byte{166});
        std::reverse(zone.placements.begin(), zone.placements.end());
        CHECK(image.mips == render::ground_contacts(zone).mips);
    }
    SUBCASE("no allocation for unsupported placements or extents") {
        SUBCASE("oversize") { zone.bounds_max.x = 50000; }
        SUBCASE("outside") { zone.placements.front().transform[3].x = 16.f; }
        SUBCASE("animated") { zone.object_animations["TREE_ACTORDEF"] = {}; }
        SUBCASE("replacement") { zone.draw_objects["TREE_ACTORDEF"] = quad_model(1); }
        SUBCASE("other prop") { zone.objects["TREE_ACTORDEF"].materials.front().frames = {"chair.bmp"}; }
        CHECK(render::ground_contacts(zone).mips.empty());
    }
}

TEST_CASE("classic ground uses a spare data slot only after the original zone textures") {
    auto zone = zone_with(1, 1);
    zone.draw_objects.clear();
    zone.bounds_min = {-16, -16, -10};
    zone.bounds_max = {16, 16, 30};
    zone.terrain.push_back(quad_model(1));
    zone.terrain[0].materials[0].frames = {"grass.tga"};
    zone.objects.at("TREE_ACTORDEF").materials[0].frames = {"bark.tga"};
    ByteWriter image;
    image.zeros(2);
    image.le<std::uint8_t>(2);
    image.zeros(9);
    image.le<std::uint16_t>(2);
    image.le<std::uint16_t>(2);
    image.le<std::uint8_t>(24);
    image.le<std::uint8_t>(0);
    image.zeros(12);
    zone.generated_files["grass.tga"] = image.take();
    zone.generated_files["bark.tga"] = zone.generated_files.at("grass.tga");
    auto counts = [&](bool enabled, std::uint32_t slots) {
        render::ZoneRenderOptions options;
        options.classic_ground = enabled;
        const auto built = render::ZoneRenderer::prepare(zone, options, slots);
        REQUIRE(built);
        return render::ZoneRenderer::prepared_counts(*built);
    };
    const auto base = counts(false, 16);
    CHECK(base.data_textures == 0);
    const auto full = counts(true, 16);
    CHECK(full.data_textures == 1);
    CHECK(full.triangles == base.triangles);
    const auto tight = counts(true, static_cast<std::uint32_t>(base.textures));
    CHECK(tight.data_textures == 0);
    CHECK(tight.out_of_slots == 0);
    zone.from_eqg = true;
    CHECK(counts(true, 16).data_textures == 0);
}

TEST_CASE("classic rail repair separates collapsed sides from the shared top") {
    std::vector<render::ZoneGpuVertex> vertices(4);
    vertices[0].position = {0, 0, 2};
    vertices[1].position = {2, 0, 2};
    vertices[2].position = {2, 0, 0};
    vertices[3].position = {2, 1, 2};
    vertices[0].uv = {0, 0};
    vertices[1].uv = vertices[2].uv = {0.2f, 0.1f};
    vertices[3].uv = {0, 1};
    std::array<std::uint32_t, 6> indices{0, 1, 2, 0, 1, 3};
    SUBCASE("bevel") {
        vertices[2].position.y = 1;
        CHECK(render::repair_timber_uvs(vertices, indices));
    }
    SUBCASE("collapsed side") {
        REQUIRE(render::repair_timber_uvs(vertices, indices));
        REQUIRE(vertices.size() == 7);
        CHECK(indices[3] == 0);
        CHECK(indices[4] == 1);
        CHECK(vertices[1].uv2 == vertices[1].uv);
        CHECK(vertices[indices[1]].uv == vertices[indices[2]].uv);
        CHECK(vertices[indices[1]].uv2 != vertices[indices[2]].uv2);
        CHECK(vertices[indices[1]].position == vertices[1].position);
    }
    SUBCASE("keep original mapping") {
        SUBCASE("authored side") { vertices[2].uv = {0, 1}; }
        SUBCASE("flat colour") { vertices[1].uv = vertices[2].uv = {0, 0}; }
        SUBCASE("diagonal mapping") { vertices[2].uv = {0.4f, 0.2f}; }
        CHECK_FALSE(render::repair_timber_uvs(vertices, indices));
        CHECK(vertices.size() == 4);
    }
}

TEST_CASE("EQG woodland: keep the swaying tree nearby and fade to two distant cards") {
    auto zone = zone_with(128, 1);
    zone.from_eqg = true;
    zone.draw_objects.clear();
    for (auto& p : zone.placements) p.vertex_colors.clear();
    auto& tree = zone.objects.at("TREE_ACTORDEF");
    tree = quad_model(160);
    tree.parts = {{0, 960, 0, false}};
    for (std::size_t i = 0; i < tree.vertices.size(); ++i) {
        auto& p = tree.vertices[i].position;
        p.y = static_cast<float>(i / 4) * 0.1f;
        p.z *= 8;
    }
    auto& mat = tree.materials.front();
    mat.frames = {"leaves.tga"};
    mat.blend = assets::BlendMode::Masked;
    mat.eqg_shader = assets::EqgShader::Alpha;
    ByteWriter image;
    image.zeros(2);
    image.le<std::uint8_t>(2);
    image.zeros(9);
    image.le<std::uint16_t>(2);
    image.le<std::uint16_t>(2);
    image.le<std::uint8_t>(24);
    image.le<std::uint8_t>(0);
    for (int i = 0; i < 12; ++i) image.le<std::uint8_t>(200);
    zone.generated_files["leaves.tga"] = image.take();

    std::uint32_t slots = 16;
    bool shared = false;
    SUBCASE("both bands") { shared = true; }
    SUBCASE("room only for the original") {
        shared = true;
        slots = 2;
    }
    SUBCASE("missing leaf image") { zone.generated_files.clear(); }
    SUBCASE("different light at one placement") { zone.placements.back().vertex_colors.assign(640, 0xffdddddd); }
    SUBCASE("classic zone") { zone.from_eqg = false; }
    render::ZoneBuild built;
    REQUIRE(render::build_zone(built, zone, {}, slots));
    CHECK(built.instances.size() == (shared ? 129 : 1));
    if (!shared || slots == 2) {
        REQUIRE(built.draws.size() == 1);
        CHECK_FALSE(built.draws.front().lod.banded());
        return;
    }
    REQUIRE(built.draws.size() == 2);
    for (const auto& d : built.draws) {
        const bool near_tree = d.index_count == 960;
        CHECK(d.chunk_count == 128);
        REQUIRE_FALSE(d.groves.empty());
        CHECK(d.groves.back().end == d.chunk_count);
        CHECK(d.groves.size() < d.chunk_count);
        CHECK(built.chunks[d.first_chunk].sways == near_tree);
        CHECK(d.frame_slots.at(0) != 0);
        CHECK(render::lod_shows(d.lod, 100, render::kSceneLod) == near_tree);
        CHECK(render::lod_shows(d.lod, 1500, render::kSceneLod));
        CHECK(render::lod_shows(d.lod, 3000, render::kSceneLod) == !near_tree);
        CHECK(render::lod_shows(d.lod, 100, render::kPointShadowLod) == near_tree);
        if (!near_tree) {
            CHECK(d.index_count == 12);
            const auto& pixels = built.images.at(d.frame_slots.front()).image.mips.front();
            CHECK(pixels.front() > pixels[pixels.size() / 2]);
        }
    }
}

namespace {

// A flat 1200 x 1200 zone with one kind of tall masked plant placed four times: enough level ground and placements
// for build_zone to grow the land's trees on the horizon past the zone's edge.
assets::Zone land_tree_zone() {
    assets::Zone zone;
    zone.name = "testland";
    zone.bounds_min = {-600.0f, -600.0f, 0.0f};
    zone.bounds_max = {600.0f, 600.0f, 40.0f};
    assets::Mesh ground;
    assets::Material grass;
    grass.name = "grass";
    grass.frames = {"grass.bmp"};
    ground.materials.push_back(grass);
    constexpr int kCells = 12;
    constexpr float kSide = 1200.0f;
    constexpr float kStep = kSide / kCells;
    constexpr float kHalf = kSide * 0.5f;
    const auto n = static_cast<std::uint32_t>(kCells + 1);
    for (int y = 0; y <= kCells; ++y)
        for (int x = 0; x <= kCells; ++x) {
            assets::Vertex v;
            v.position = {-kHalf + kStep * static_cast<float>(x), -kHalf + kStep * static_cast<float>(y), 0.0f};
            v.normal = {0.0f, 0.0f, 1.0f};
            v.uv = {v.position.x / 128.0f, v.position.y / 128.0f};
            ground.vertices.push_back(v);
        }
    for (int y = 0; y < kCells; ++y)
        for (int x = 0; x < kCells; ++x) {
            const auto at = static_cast<std::uint32_t>(y) * n + static_cast<std::uint32_t>(x);
            ground.indices.insert(ground.indices.end(), {at, at + 1, at + n + 1, at, at + n + 1, at + n});
        }
    assets::MeshPart part;
    part.index_count = static_cast<std::uint32_t>(ground.indices.size());
    ground.parts.push_back(part);
    zone.terrain.push_back(std::move(ground));

    assets::Mesh tree;
    assets::Material leaves;
    leaves.name = "tree";
    leaves.frames = {"leaves.tga"};
    leaves.blend = assets::BlendMode::Masked;
    tree.materials.push_back(leaves);
    for (int k = 0; k < 8; ++k) {
        assets::Vertex v;
        v.position = {(k & 1) ? 4.0f : -4.0f, (k & 2) ? 4.0f : -4.0f, (k & 4) ? 40.0f : 0.0f};
        v.normal = glm::normalize(v.position - glm::vec3(0.0f, 0.0f, 20.0f));
        v.uv = {(k & 1) ? 1.0f : 0.0f, (k & 4) ? 1.0f : 0.0f};
        tree.vertices.push_back(v);
    }
    tree.indices = {0, 1, 3, 0, 3, 2, 4, 6, 7, 4, 7, 5, 0, 4, 5, 0, 5, 1,
                    2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 5, 7, 1, 7, 3};
    assets::MeshPart tree_part;
    tree_part.index_count = static_cast<std::uint32_t>(tree.indices.size());
    tree.parts.push_back(tree_part);
    zone.objects["TREE_ACTORDEF"] = std::move(tree);
    for (int i = 0; i < 4; ++i) {
        assets::Placement p;
        p.actor = "TREE_ACTORDEF";
        p.transform = glm::translate(glm::mat4(1.0f),
                                     glm::vec3(i % 2 ? 100.0f : -100.0f, i < 2 ? -100.0f : 100.0f, 0.0f));
        zone.placements.push_back(std::move(p));
    }
    // A 2 x 2 opaque TGA the impostor reads for the tree's leaves.
    ByteWriter image;
    image.zeros(2);
    image.le<std::uint8_t>(2);
    image.zeros(9);
    image.le<std::uint16_t>(2);
    image.le<std::uint16_t>(2);
    image.le<std::uint8_t>(24);
    image.le<std::uint8_t>(0);
    for (int i = 0; i < 12; ++i) image.le<std::uint8_t>(200);
    zone.generated_files["leaves.tga"] = image.take();
    return zone;
}

bool same_run(const render::ZoneRun& a, const render::ZoneRun& b) {
    return a.first_index == b.first_index && a.index_count == b.index_count && a.instance == b.instance &&
           a.instance_count == b.instance_count;
}

bool same_runs(const std::vector<render::ZoneRun>& a, const std::vector<render::ZoneRun>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (!same_run(a[i], b[i])) return false;
    return true;
}

std::vector<render::ZoneRun> test_draw_runs(const render::ZoneDraw& d, std::span<const render::ZoneChunk> chunks,
                                            const render::Frustum& frustum, const render::ZoneLod& lod) {
    std::vector<render::ZoneRun> out;
    const auto keep = [&](const render::ZoneChunk& c) {
        return render::box_in_frustum(frustum, render::Box{c.box_min, c.box_max});
    };
    render::zone_draw_runs(d, chunks, lod, render::kSceneLod, keep, [&](const render::ZoneRun& r) { out.push_back(r); });
    return out;
}

render::ZoneBandRuns test_draw_band_runs(const render::ZoneDraw& d, std::span<const render::ZoneChunk> chunks,
                                         const render::Frustum& frustum, const render::ZoneLod& lod,
                                         const glm::vec3& eye) {
    render::ZoneBandRuns out;
    const auto keep = [&](const render::ZoneChunk& c) {
        return render::box_in_frustum(frustum, render::Box{c.box_min, c.box_max});
    };
    render::zone_band_runs(d, chunks, lod, render::kSceneLod, eye, keep, out);
    return out;
}

bool same_band_runs(const render::ZoneBandRuns& a, const render::ZoneBandRuns& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t band = 0; band < a.size(); ++band) {
        if (a[band].size() != b[band].size()) return false;
        for (std::size_t i = 0; i < a[band].size(); ++i)
            if (!same_run(a[band][i].run, b[band][i].run)) return false;
    }
    return true;
}

} // namespace

TEST_CASE("Land trees are culled in groves whose boxes hold their trees, and tighter boxes drop some") {
    const auto zone = land_tree_zone();
    render::ZoneRenderOptions options;
    options.threads = 1;
    render::ZoneBuild built;
    REQUIRE(render::build_zone(built, zone, options, 64));

    std::vector<std::size_t> tree_draws;
    for (std::size_t i = 0; i < built.draws.size(); ++i)
        if (built.draws[i].land_trees) tree_draws.push_back(i);
    REQUIRE_FALSE(tree_draws.empty());

    std::vector<glm::vec3> tree_centres;
    for (const std::size_t di : tree_draws) {
        const render::ZoneDraw& d = built.draws[di];
        REQUIRE(d.chunk_count > 0);
        REQUIRE_FALSE(d.groves.empty());
        CHECK(d.groves.back().end == d.chunk_count);
        std::uint32_t begin = 0;
        for (const auto& group : d.groves) {
            CHECK(group.end > begin);
            CHECK(group.end <= d.chunk_count);
            for (std::uint32_t k = begin; k < group.end; ++k) {
                const render::ZoneChunk& c = built.chunks[d.first_chunk + k];
                CHECK(glm::all(glm::greaterThanEqual(c.box_min, group.low)));
                CHECK(glm::all(glm::lessThanEqual(c.box_max, group.high)));
            }
            begin = group.end;
        }
        for (std::uint32_t k = 0; k < d.chunk_count; ++k) {
            const render::ZoneChunk& c = built.chunks[d.first_chunk + k];
            tree_centres.push_back(0.5f * (c.box_min + c.box_max));
        }
    }
    REQUIRE_FALSE(tree_centres.empty());

    std::vector<render::ZoneDraw> empty_draws, tight_draws;
    for (const std::size_t di : tree_draws) {
        const render::ZoneDraw& d = built.draws[di];
        render::ZoneDraw empty = d;
        empty.groves.clear();
        empty_draws.push_back(std::move(empty));
        render::ZoneDraw tight = d;
        for (auto& group : tight.groves) {
            const glm::vec3 middle = 0.5f * (group.low + group.high);
            group.low = group.high = middle;
        }
        tight_draws.push_back(std::move(tight));
    }

    struct TestCamera {
        glm::mat4 view_proj;
        glm::vec3 eye;
    };
    constexpr int kCentres = 30;
    constexpr float kDegrees[] = {63.0f, 119.0f};
    std::vector<TestCamera> cameras;
    for (const float degrees : kDegrees) {
        for (int ci = 0; ci < kCentres; ++ci) {
            const glm::vec3 centre = tree_centres[static_cast<std::size_t>(ci) * tree_centres.size() /
                                                  static_cast<std::size_t>(kCentres)];
            for (int kind = 0; kind < 4; ++kind) {
                const float angle =
                    2.0f * 3.14159265358979323846f * (static_cast<float>(ci) + 0.25f * static_cast<float>(kind)) /
                    static_cast<float>(kCentres);
                const glm::vec3 side(std::cos(angle), std::sin(angle), 0.0f);
                render::FlyCamera camera;
                camera.fov_units = game::iso_fov_units(degrees);
                camera.near_plane = 1.0f;
                if (kind == 0)
                    camera.position = centre + side * 40.0f; // in the trees
                else if (kind == 1)
                    camera.position = centre + side * 300.0f + glm::vec3(0.0f, 0.0f, 20.0f); // round them
                else if (kind == 2)
                    camera.position = centre + side * 600.0f + glm::vec3(0.0f, 0.0f, 400.0f); // above
                else
                    camera.position = centre - side * 150.0f + glm::vec3(0.0f, 0.0f, 700.0f); // high above
                const glm::vec3 to = centre - camera.position;
                camera.yaw = std::atan2(to.y, to.x);
                camera.pitch = std::atan2(to.z, std::hypot(to.x, to.y));
                const glm::mat4 proj = camera.projection(1280, 720, 16000.0f);
                cameras.push_back({proj * camera.view(), camera.position});
            }
        }
    }
    REQUIRE(cameras.size() >= 200);

    bool tighter_changes_any = false;
    for (const TestCamera& camera : cameras) {
        const render::Frustum frustum = render::frustum_from(camera.view_proj);
        render::ZoneLod lod;
        lod.eye = camera.eye;
        for (std::size_t i = 0; i < tree_draws.size(); ++i) {
            const render::ZoneDraw& d = built.draws[tree_draws[i]];
            const auto real = test_draw_runs(d, built.chunks, frustum, lod);
            const auto empty = test_draw_runs(empty_draws[i], built.chunks, frustum, lod);
            CHECK(same_runs(real, empty));
            const auto tight = test_draw_runs(tight_draws[i], built.chunks, frustum, lod);
            if (!same_runs(tight, empty)) tighter_changes_any = true;

            const auto real_bands = test_draw_band_runs(d, built.chunks, frustum, lod, camera.eye);
            const auto empty_bands = test_draw_band_runs(empty_draws[i], built.chunks, frustum, lod, camera.eye);
            CHECK(same_band_runs(real_bands, empty_bands));
            const auto tight_bands = test_draw_band_runs(tight_draws[i], built.chunks, frustum, lod, camera.eye);
            if (!same_band_runs(tight_bands, empty_bands)) tighter_changes_any = true;
        }
    }
    CHECK(tighter_changes_any);
}
