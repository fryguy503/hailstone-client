// Replacement models in the zone renderer's build (render/zone_renderer.h): each mesh once, drawn instanced at its
// placements, its levels of detail kept apart.

#include <doctest/doctest.h>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/zone.h"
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

} // namespace

TEST_CASE("zone models: a replacement mesh is stored once and drawn at each placement") {
    const auto prepared = render::ZoneRenderer::prepare(zone_with(5, 3), {}, 16);
    REQUIRE(prepared);
    const auto n = render::ZoneRenderer::prepared_counts(*prepared);
    CHECK(n.vertices == 12); // three levels of four corners, once
    CHECK(n.indices == 18);
    CHECK(n.instances == 5);
    CHECK(n.triangles == 30); // each level's two triangles at each of the five
    CHECK(n.chunks == 15);    // a chunk for each level at each placement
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
    CHECK(n.instances == (share ? zone.placements.size() : 0u));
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
