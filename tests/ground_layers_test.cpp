// The classic ground that reads its detail layers in its own pixel (render/ground_layers.h): the numbers its corners
// carry, which grounds do so, and that they name what the layers' own draws would blend, in that order.

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include "assets/zone.h"
#include "core/byte_io.h"
#include "render/ground_layers.h"
#include "render/zone_build.h"
#include "render/zone_draw_plan.h"

using namespace hailstone;
using render::GroundLayerNumbers;

namespace {

// A palette map of one row: entry `i` at u = i / 4, none at 3 / 4.
std::vector<std::byte> palette_row() {
    constexpr std::uint32_t kOffset = 14 + 40 + 256 * 4;
    std::vector<std::byte> d(kOffset + 4);
    const auto put32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(d.data() + at, &v, 4); };
    d[0] = std::byte{'B'}, d[1] = std::byte{'M'};
    put32(2, static_cast<std::uint32_t>(d.size()));
    put32(10, kOffset), put32(14, 40), put32(18, 4), put32(22, 1);
    d[26] = std::byte{1}, d[28] = std::byte{8};
    for (std::uint8_t i = 0; i < 4; ++i) d[kOffset + i] = std::byte{i};
    return d;
}

std::vector<std::byte> small_tga() {
    ByteWriter image;
    image.zeros(2);
    image.le<std::uint8_t>(2);
    image.zeros(9);
    image.le<std::uint16_t>(2);
    image.le<std::uint16_t>(2);
    image.le<std::uint8_t>(24);
    image.le<std::uint8_t>(0);
    image.zeros(12);
    return image.take();
}

// Four triangles that share corners: under three layers, two, one and none. The entries' textures are not in their
// order by name, which is the order they are drawn in.
assets::Zone palette_zone() {
    assets::Zone zone;
    assets::Mesh ground;
    assets::Material grass;
    grass.name = "grass";
    grass.frames = {"grass.tga"};
    grass.detail_palette = "pal.bmp";
    grass.detail_layers = {{"c.tga", 18.0f}, {"a.tga", 36.0f}, {"b.tga", 54.0f}};
    ground.materials.push_back(grass);
    const std::array<std::pair<glm::vec2, float>, 7> corners{{{{0, 0}, 0.0f},      // entry 0
                                                              {{10, 0}, 0.25f},    // 1
                                                              {{10, 10}, 0.5f},    // 2
                                                              {{0, 10}, 0.75f},    // none
                                                              {{20, 10}, 0.75f},
                                                              {{20, 20}, 0.75f},
                                                              {{10, 20}, 0.75f}}};
    for (const auto& [at, u] : corners) {
        assets::Vertex v;
        v.position = {at, 0};
        v.normal = {0, 0, 1};
        v.uv = {u, 0};
        ground.vertices.push_back(v);
    }
    ground.indices = {0, 1, 2, 0, 2, 3, 1, 4, 3, 4, 5, 6};
    assets::MeshPart part;
    part.index_count = static_cast<std::uint32_t>(ground.indices.size());
    ground.parts.push_back(part);
    zone.terrain = {ground};
    zone.generated_files["pal.bmp"] = palette_row();
    for (const char* name : {"grass.tga", "a.tga", "b.tga", "c.tga"}) zone.generated_files[name] = small_tga();
    return zone;
}

render::ZoneBuild build(const assets::Zone& zone, bool ground_layers = true) {
    render::ZoneBuild out;
    render::ZoneRenderOptions options;
    options.ground_layers = ground_layers;
    REQUIRE(render::build_zone(out, zone, options, 64));
    return out;
}

const render::ZoneDraw& ground_draw(const render::ZoneBuild& b) {
    for (const auto& d : b.draws)
        if (d.mode == render::zone_mode::kClassic) return d;
    FAIL("no ground");
    return b.draws.front();
}

std::size_t layer_draws(const render::ZoneBuild& b) {
    return static_cast<std::size_t>(std::count_if(
        b.draws.begin(), b.draws.end(), [](const auto& d) { return d.mode == render::zone_mode::kWldDetail; }));
}

// What one layer puts on a triangle: its texture, its box (min x, min y, max x, max y) and each corner's texture
// coordinate and weight, the corners in order of their positions.
struct Blend {
    std::uint32_t slot = 0;
    glm::vec4 box{0.0f};
    std::array<std::pair<float, std::uint32_t>, 3> corners{};
    bool operator==(const Blend&) const = default;
};
using Triangle = std::array<std::array<float, 2>, 3>;

template <class Corner>
void add_blend(std::map<Triangle, std::vector<Blend>>& out, const render::ZoneBuild& b, std::uint32_t first,
               Blend blend, Corner&& corner) {
    std::array<std::pair<std::array<float, 2>, std::pair<float, std::uint32_t>>, 3> c;
    for (std::uint32_t k = 0; k < 3; ++k) {
        const auto& v = b.vertices[b.indices[first + k]];
        c[k] = {{v.position.x, v.position.y}, corner(v)};
    }
    std::sort(c.begin(), c.end());
    for (std::size_t k = 0; k < 3; ++k) blend.corners[k] = c[k].second;
    out[{c[0].first, c[1].first, c[2].first}].push_back(blend);
}

// By triangle, the layers in the order they blend: as the layers' own draws have them, and as the ground's corners.
std::map<Triangle, std::vector<Blend>> drawn_blends(const render::ZoneBuild& b) {
    std::map<Triangle, std::vector<Blend>> out;
    for (const auto& d : b.draws) {
        if (d.mode != render::zone_mode::kWldDetail) continue;
        for (std::uint32_t i = d.first_index; i < d.first_index + d.index_count; i += 3) {
            const auto& v = b.vertices[b.indices[i]];
            add_blend(out, b, i, {d.frame_slots[0], {v.uv2, v.light_or_sway.x, v.light_or_sway.y}, {}},
                      [](const auto& c) { return std::pair{c.uv.x, c.color2 >> 24}; });
        }
    }
    return out;
}
std::map<Triangle, std::vector<Blend>> ground_blends(const render::ZoneBuild& b) {
    std::map<Triangle, std::vector<Blend>> out;
    const auto& d = ground_draw(b);
    for (std::uint32_t i = d.first_index; i < d.first_index + d.index_count; i += 3) {
        const glm::vec2 packed = b.vertices[b.indices[i]].uv2;
        for (std::uint32_t k = 1; k < 3; ++k) CHECK(b.vertices[b.indices[i + k]].uv2 == packed);
        const auto numbers = render::unpack_ground_layers(packed);
        for (std::size_t n = 0; n < numbers.size() && numbers[n] != 0; ++n) {
            const auto& layer = b.ground_layers.at(numbers[n]);
            add_blend(out, b, i, {layer.slot, layer.box, {}}, [&](const auto& c) {
                return std::pair{c.uv.x * layer.uv_scale, c.color2 >> (8 * n) & 0xffu};
            });
        }
    }
    return out;
}

} // namespace

TEST_CASE("ground layers: three numbers of 16 bits come back whole from two floats") {
    for (const GroundLayerNumbers n : {GroundLayerNumbers{0, 0, 0}, GroundLayerNumbers{1, 0, 0},
                                       GroundLayerNumbers{0xffff, 0xffff, 0xffff},
                                       GroundLayerNumbers{0xfffe, 0x0100, 1},
                                       GroundLayerNumbers{0x1234, 0x00ff, 0xabcd}, GroundLayerNumbers{1, 0xff00, 2}}) {
        const glm::vec2 packed = render::pack_ground_layers(n);
        CHECK(packed.x < 16777216.0f);
        CHECK(packed.y < 16777216.0f);
        CHECK(render::unpack_ground_layers(packed) == n);
    }
    CHECK(render::kMaxGroundLayers == 65535);
}

TEST_CASE("ground layers: a triangle takes three and no fourth") {
    GroundLayerNumbers n{};
    CHECK(render::add_ground_layer(n, 7));
    CHECK(render::add_ground_layer(n, 9));
    CHECK(render::add_ground_layer(n, 11));
    CHECK_FALSE(render::add_ground_layer(n, 13));
    CHECK(n == GroundLayerNumbers{7, 9, 11});
}

TEST_CASE("ground layers: a corner is copied once for each set of layers") {
    render::GroundLayerCorners corners(2);
    std::uint32_t made = 0;
    const auto make = [&] { return 100 + made++; };
    CHECK(corners.at(0, {1, 0, 0}, make) == 100);
    CHECK(corners.at(0, {1, 2, 0}, make) == 101);
    CHECK(corners.at(1, {1, 0, 0}, make) == 102);
    CHECK(corners.at(0, {1, 0, 0}, make) == 100);
    CHECK(corners.at(0, {1, 2, 0}, make) == 101);
    CHECK(made == 3);
}

TEST_CASE("ground layers: the ground names what its layers' draws blend, in their order") {
    const auto zone = palette_zone();
    const auto b = build(zone);
    const auto plain = build(zone, false);
    CHECK(ground_draw(b).ground_layers);
    CHECK(layer_draws(b) == 0);
    CHECK(layer_draws(plain) == 3);
    const auto drawn = drawn_blends(plain), ground = ground_blends(b);
    CHECK(drawn == ground);
    CHECK(b.vertices.size() < plain.vertices.size());
    CHECK(b.indices.size() < plain.indices.size());
    // Under three layers, two and one; the fourth triangle has none.
    std::vector<std::size_t> counts;
    for (const auto& [triangle, blends] : ground) counts.push_back(blends.size());
    std::sort(counts.begin(), counts.end());
    CHECK(counts == std::vector<std::size_t>{1, 2, 3});
    // The ground's draw names each of its layers' textures once.
    const auto& slots = ground_draw(b).layer_slots;
    CHECK(slots.size() == 3);
    std::vector<std::uint32_t> sorted = slots;
    std::sort(sorted.begin(), sorted.end());
    CHECK(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end());
    for (std::size_t i = 1; i < b.ground_layers.size(); ++i)
        CHECK(std::find(slots.begin(), slots.end(), b.ground_layers[i].slot) != slots.end());
}

TEST_CASE("ground layers: a single layer weighs by the vertex colour's alpha") {
    auto zone = palette_zone();
    auto& mesh = zone.terrain.front();
    mesh.materials.front().detail_palette.clear();
    mesh.materials.front().detail_layers = {{"a.tga", 4.0f}};
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i)
        mesh.vertices[i].color = 0x00808080u | static_cast<std::uint32_t>(i * 30) << 24;
    const auto b = build(zone);
    const auto plain = build(zone, false);
    CHECK(layer_draws(b) == 0);
    const auto ground = ground_blends(b);
    CHECK(ground.size() == 4);
    CHECK(drawn_blends(plain) == ground);
    CHECK(b.vertices.size() < plain.vertices.size());
    CHECK(b.indices.size() < plain.indices.size());
}

TEST_CASE("ground layers: without the option the vertices stay plain and the layers are drawn") {
    const auto b = build(palette_zone(), false);
    CHECK_FALSE(ground_draw(b).ground_layers);
    CHECK(layer_draws(b) == 3);
    CHECK(b.ground_layers.size() == 1);
    CHECK(ground_blends(b).empty());
}

TEST_CASE("ground layers: ground lit in another way than its layer keeps the layer's draws") {
    const auto kept = [](auto&& change) {
        auto zone = palette_zone();
        change(zone.terrain.front().materials.front());
        const auto b = build(zone);
        CHECK(layer_draws(b) == 3);
        CHECK(b.ground_layers.size() == 1);
        for (const auto& d : b.draws) CHECK_FALSE(d.ground_layers);
    };
    kept([](assets::Material& m) { m.blend = assets::BlendMode::Masked; });
    kept([](assets::Material& m) { m.blend = assets::BlendMode::Transparent50; });
    kept([](assets::Material& m) { m.effect.normal_map = "a.tga"; });
    kept([](assets::Material& m) { m.effect.coverage_map = "a.tga"; });
}

TEST_CASE("ground layers: ground past the last number keeps its layers' draws") {
    // One batch a mesh: 65,535 fit, the last mesh's does not.
    assets::Zone zone;
    assets::Mesh mesh;
    assets::Material m;
    m.name = "ground";
    m.frames = {"grass.tga"};
    m.detail_layers = {{"a.tga", 1.0f}};
    mesh.materials.push_back(m);
    for (const glm::vec3 p : {glm::vec3(0, 0, 0), glm::vec3(1, 0, 0), glm::vec3(1, 1, 0)}) {
        assets::Vertex v;
        v.position = p;
        v.normal = {0, 0, 1};
        mesh.vertices.push_back(v);
    }
    mesh.indices = {0, 1, 2};
    assets::MeshPart part;
    part.index_count = 3;
    mesh.parts.push_back(part);
    zone.terrain.assign(render::kMaxGroundLayers + 1, mesh);
    const auto b = build(zone);
    CHECK(b.ground_layers.size() == render::kMaxGroundLayers + 1);
    CHECK(layer_draws(b) == 1);
    for (const auto& d : b.draws)
        if (d.mode == render::zone_mode::kWldDetail) CHECK(d.index_count == 3);
}

TEST_CASE("ground layers: the coarser ground levels keep the plain vertices") {
    auto zone = palette_zone();
    const auto ground = zone.terrain.front();
    zone.draw_terrain = {ground};
    zone.draw_terrain_source = {{0, 1, 2, 3}};
    zone.draw_terrain_levels.resize(1);
    for (auto& level : zone.draw_terrain_levels[0]) level = {ground.indices, {0, 1, 2, 3}, ground.parts};
    zone.draw_terrain_error = {std::vector<std::array<float, 2>>(4, {0.2f, 0.9f})};
    const auto b = build(zone);
    const auto plain = build(zone, false);
    CHECK(layer_draws(b) == 0);
    CHECK(drawn_blends(plain) == ground_blends(b));
    CHECK(b.vertices.size() < plain.vertices.size());
    CHECK(b.indices.size() < plain.indices.size());
    const auto& d = ground_draw(b);
    REQUIRE(d.chunk_count == 1);
    const auto& chunk = b.chunks[d.first_chunk];
    REQUIRE(chunk.cell != render::kNoGroundCell);
    CHECK(b.ground_cells[chunk.cell].min_coarse > render::kDetailReach); // coarser only where no layer shows
    for (const auto& range : chunk.coarse)
        for (std::uint32_t i = 0; i < range.count; ++i)
            CHECK(b.vertices[b.indices[range.first + i]].uv2 == glm::vec2(0.0f));
}

TEST_CASE("ground layers: one ground draw keeps every layer's slot") {
    assets::Zone zone;
    const auto add_mesh = [&](const char* layer) {
        assets::Mesh mesh;
        assets::Material m;
        m.name = "ground";
        m.frames = {"grass.tga"};
        m.detail_layers = {{layer, 1.0f}};
        mesh.materials.push_back(m);
        for (const glm::vec3 p : {glm::vec3(0, 0, 0), glm::vec3(1, 0, 0), glm::vec3(0, 1, 0)}) {
            assets::Vertex v;
            v.position = p;
            v.normal = {0, 0, 1};
            mesh.vertices.push_back(v);
        }
        mesh.indices = {0, 1, 2};
        assets::MeshPart part;
        part.index_count = 3;
        mesh.parts.push_back(part);
        zone.terrain.push_back(std::move(mesh));
    };
    add_mesh("a.tga");
    add_mesh("b.tga");
    for (const char* name : {"grass.tga", "a.tga", "b.tga"}) zone.generated_files[name] = small_tga();
    const auto b = build(zone);
    CHECK(layer_draws(b) == 0);
    CHECK(b.ground_layers.size() == 3);
    const auto& slots = ground_draw(b).layer_slots;
    CHECK(slots.size() == 2);
    for (std::size_t i = 1; i < b.ground_layers.size(); ++i)
        CHECK(std::count(slots.begin(), slots.end(), b.ground_layers[i].slot) == 1);
}

TEST_CASE("ground layers: the flag comes with the ground, whatever the light") {
    render::ZoneDraw ground, plain;
    ground.ground_layers = true;
    CHECK(render::zone_ground_layers(ground) == render::zone_flags::kGroundLayers);
    CHECK(render::zone_ground_layers(plain) == 0);
}
