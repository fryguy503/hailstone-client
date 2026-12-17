// Replacement models in the zone renderer's build (render/zone_renderer.h): each mesh once, drawn instanced at its
// placements, its levels of detail kept apart.

#include <algorithm>
#include <array>
#include <doctest/doctest.h>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/zone.h"
#include "core/byte_io.h"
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

} // namespace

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
    CHECK(counts.vertices == (split ? 24 : 12));
    CHECK(counts.instances == 4);
    CHECK(tree.vertices.front().position.z == -2.0f);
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
    CHECK(n.vertices == 12); // three levels of four corners, once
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
