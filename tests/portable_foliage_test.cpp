#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
#include <vector>

#include "assets/zone.h"
#include "assets/zone_flora.h"
#include "core/png_write.h"
#include "render/atmosphere.h"
#include "render/camera.h"
#include "render/flora_rules.h"
#include "render/portable_effects.h"
#include "render/portable_foliage.h"
#include "render/portable_zone.h"
#include "render/renderer.h"
#include "render/scene_lighting.h"
#include "render/scene_options.h"
#include "render/weather_look.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

struct Trace {
    int live = 0;
    std::uint64_t next = 0;
    std::vector<rhi::Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<std::uint8_t> texels;

    static rhi::Device* create(const rhi::DeviceOptions& options, rhi::Error&) {
        return new rhi::Device{
            options.sdl_window,
            [](void* self, rhi::BufferKind kind, const void* data, std::uint64_t bytes, rhi::Error&) {
                auto& trace = *static_cast<Trace*>(self);
                const auto n = static_cast<std::size_t>(bytes);
                if (kind == rhi::BufferKind::Vertex) {
                    trace.vertices.resize(n / sizeof(rhi::Vertex));
                    std::memcpy(trace.vertices.data(), data, n);
                } else {
                    trace.indices.resize(n / sizeof(std::uint32_t));
                    std::memcpy(trace.indices.data(), data, n);
                }
                ++trace.live;
                return rhi::Buffer{++trace.next};
            },
            [](void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t* pixels, rhi::Error&) {
                auto& trace = *static_cast<Trace*>(self);
                trace.texels.assign(pixels, pixels + w * h * 4);
                ++trace.live;
                return rhi::Texture{++trace.next};
            },
            [](void* self, rhi::Buffer) { --static_cast<Trace*>(self)->live; },
            [](void* self, rhi::Texture) { --static_cast<Trace*>(self)->live; },
            [](void*, const rhi::Frame&, rhi::Error&) { return rhi::Status::Ok; }
        };
    }

    Renderer renderer() {
        const rhi::Backend backend{rhi::kAbi, sizeof(rhi::Backend), "foliage", create, [](rhi::Device* device) {
            static_cast<Trace*>(device->self)->live = 0;
            delete device;
        }, rhi::Surface::Native};
        return Renderer(RendererModule::builtin(backend, "foliage"), {.sdl_window = this});
    }
};

} // namespace

TEST_CASE("Portable foliage: native crossed atlas plant, cached buffers and view culling") {
    Trace trace;
    auto renderer = trace.renderer();
    assets::Zone zone;
    auto& flora = zone.flora;
    auto& def = flora.definitions.emplace_back();
    def.texture = "rhi_fern.png";
    def.cross = def.quad_texture = def.inherit_vertex_color = true;
    def.texture_index = 1;
    const std::array<std::byte, 4> pixel{std::byte{8}, std::byte{10}, std::byte{12}, std::byte{213}};
    const auto png = encode_png_rgba(pixel, 1, 1);
    const auto bytes = std::as_bytes(std::span(png));
    zone.generated_files[def.texture].assign(bytes.begin(), bytes.end());
    flora.definitions.push_back(def);
    flora.tile_size = 128;
    flora.tiles.push_back({glm::vec2(0), 0, 4});
    flora.tiles.push_back({glm::vec2(0), 0xffffffffu, 2}); // invalid range
    flora.instances.resize(4);
    flora.instances[0].color = 0xff804020u;
    flora.instances[1].definition = 55;
    flora.instances[2].width = std::numeric_limits<float>::quiet_NaN();
    flora.instances[3].height = -2;
    const glm::mat4 vp(1);
    const glm::vec3 eye(0);
    std::vector<rhi::Draw> draws;
    {
        PortableFoliage plants(renderer, zone);
        CHECK(trace.live == 2); // White and one shared fern picture.
        REQUIRE(trace.texels.size() == 4);
        CHECK(trace.texels[1] == 10);
        CHECK(trace.texels[3] == 213);
        CHECK(plants.append(draws, vp, eye) == 0);
        plants.wait_idle();
        auto away = vp;
        away[3].x = 20;
        CHECK(plants.append(draws, away, eye) == 0);
        CHECK(trace.live == 2); // Invisible completed tiles remain on the CPU.
        CHECK(plants.append(draws, vp, eye) == 1);
        REQUIRE(draws.size() == 1);
        CHECK(draws[0].index_count == 12);
        CHECK(draws[0].blend == rhi::Blend::Cutout);
        CHECK(draws[0].light[15] == 5);
        CHECK(draws[0].light[5] == -1);
        REQUIRE(trace.vertices.size() == 8);
        REQUIRE(trace.indices.size() == 12);
        REQUIRE(plants.draw_bounds().size() == 1);
        const auto& box = plants.draw_bounds().front();
        CHECK(box.min == glm::vec3(-0.5f, -0.5f, 0));
        CHECK(box.max == glm::vec3(0.5f, 0.5f, 1));
        CHECK(trace.vertices[0].x == -0.5f);
        CHECK(trace.vertices[4].y == -0.5f);
        CHECK(trace.vertices[0].u == 0.5f);
        CHECK(trace.vertices[0].v == 0.5f);
        CHECK(trace.vertices[2].z == 1);
        CHECK(trace.vertices[2].u == 1);
        CHECK(trace.vertices[2].v == 0);
        // Preserve the full tint range. The shader scales from neutral 128
        // after decoding the plant's picture into linear light.
        CHECK(trace.vertices[0].r == 32);
        CHECK(trace.vertices[0].g == 64);
        CHECK(trace.vertices[0].b == 128);
        CHECK(trace.vertices[0].sky == -1);
        CHECK(trace.vertices[2].sky == 0);
        const float clear[4]{};
        CHECK(renderer.present(16, 16, draws, clear));
        const auto uploads = trace.next;
        draws.clear();
        CHECK(plants.append(draws, vp, eye) == 1);
        CHECK(trace.next == uploads);
        renderer.restart(false);
        CHECK(renderer.present(16, 16, draws, clear));
        draws.clear();
        CHECK(plants.append(draws, vp, glm::vec3(2000)) == 0);
        CHECK(draws.empty());
        CHECK(plants.draw_bounds().empty());
        CHECK(trace.live == 2);
    }
    CHECK(trace.live == 0);
}

TEST_CASE("Portable foliage: density changes keep surviving blades on the same slope") {
    Trace trace;
    auto renderer = trace.renderer();
    assets::Zone zone;
    auto& flora = zone.flora;
    flora.tile_size = assets::kZoneFloraTile;
    flora.tiles.push_back({glm::vec2(0), 0, 2});
    auto& patch = flora.instances.emplace_back();
    patch.definition = assets::kLawnDefinition;
    patch.width = assets::kLawnCell;
    patch.slope = {0.25f, -0.2f};
    flora.instances.push_back(patch);
    flora.instances.back().cover = 0;
    const glm::mat4 vp(1);
    const glm::vec3 eye(0);
    std::vector<rhi::Draw> draws;
    {
        PortableFoliage plants(renderer, zone);
        plants.append(draws, vp, eye);
        plants.wait_idle();
        CHECK(plants.append(draws, vp, eye) == 1);
        REQUIRE(draws.size() == 1);
        CHECK(draws[0].blend == rhi::Blend::Opaque);
        CHECK(draws[0].light[5] == 1);
        CHECK(draws[0].index_count == lawn_lod_blades(0) * 15);
        REQUIRE(trace.vertices.size() == lawn_lod_blades(0) * 11);
        REQUIRE(trace.indices.size() == draws[0].index_count);
        for (auto i : trace.indices) REQUIRE(i < trace.vertices.size());
        REQUIRE(plants.draw_bounds().size() == 1);
        const auto& box = plants.draw_bounds().front();
        for (const auto& v : trace.vertices) {
            const glm::vec3 p(v.x, v.y, v.z);
            CHECK(glm::all(glm::greaterThanEqual(p, box.min)));
            CHECK(glm::all(glm::lessThanEqual(p, box.max)));
        }
        const auto& a = trace.vertices[0];
        const auto& b = trace.vertices[1];
        const float x = (a.x + b.x) * 0.5f, y = (a.y + b.y) * 0.5f;
        CHECK(a.z == doctest::Approx(0.25f * x - 0.2f * y));
        CHECK(trace.vertices[2].z > a.z);
        CHECK(trace.vertices[2].z == doctest::Approx(a.z + 0.5f * a.nz));
        CHECK(trace.vertices[4].z == doctest::Approx(a.z + a.nz));
        CHECK(trace.vertices[4].v == 2);
        CHECK(trace.vertices[7].nz < a.nz);
        CHECK(trace.vertices[10].nz < a.nz);
        CHECK(trace.vertices[10].sky == a.sky);
        CHECK(box.max.x >= trace.vertices[4].x + 0.9f * a.nz);
        CHECK(box.min.x <= trace.vertices[4].x - 0.9f * a.nz);
        const float original_height = a.nz;
        const auto before = draws[0].vertices.id;
        draws.clear();
        plants.set_density(0);
        CHECK(plants.append(draws, vp, eye) == 1);
        REQUIRE(draws.size() == 1);
        CHECK(draws[0].vertices.id == before);
        plants.wait_idle();
        draws.clear();
        CHECK(plants.append(draws, vp, eye) == 1);
        REQUIRE(draws.size() == 1);
        CHECK(draws[0].vertices.id != before);
        CHECK(draws[0].index_count == lawn_lod_blades(0, kMinGrassDensity) * 15);
        REQUIRE(trace.vertices.size() >= 3);
        CHECK((trace.vertices[0].x + trace.vertices[1].x) * 0.5f == doctest::Approx(x));
        CHECK((trace.vertices[0].y + trace.vertices[1].y) * 0.5f == doctest::Approx(y));
        CHECK(trace.vertices[0].nz == original_height);
        plants.set_meadow(true);
        plants.prewarm(vp, eye);
        draws.clear();
        CHECK(plants.append(draws, vp, eye) == 1);
        REQUIRE(draws.size() == 1);
        CHECK(draws[0].light[5] == 2);
        REQUIRE(trace.vertices.size() == lawn_lod_blades(0, kMinGrassDensity) * 11);
        CHECK(trace.vertices[0].nz != original_height);
        CHECK((trace.vertices[0].x + trace.vertices[1].x) * 0.5f == doctest::Approx(x));
        const glm::vec3 far_eye(kLawnMid + 1.0f, 0, 0);
        plants.prewarm(vp, far_eye);
        draws.clear();
        CHECK(plants.append(draws, vp, far_eye) == 1);
        REQUIRE(draws.size() == 1);
        CHECK(draws[0].index_count == lawn_lod_blades(2, kMinGrassDensity) * 3);
        REQUIRE(trace.vertices.size() == draws[0].index_count);
        CHECK(trace.vertices[2].v == 2.5f);
        CHECK(trace.live == 3);
    }
    CHECK(trace.live == 0);
}

TEST_CASE("Portable foliage: shared gusts, planted roots, sway bounds and receiver-only shadows") {
    Trace trace;
    auto renderer = trace.renderer();
    assets::Zone zone;
    auto& flora = zone.flora;
    auto& def = flora.definitions.emplace_back();
    def.sway = true;
    def.sway_period = 2.0f;
    def.sway_displacement = 0.6f;
    flora.tile_size = assets::kZoneFloraTile;
    flora.tiles.push_back({glm::vec2(0), 0, 1});
    flora.instances.emplace_back().height = 4.0f;
    PortableZone scene(renderer, zone);
    PortableFoliage plants(renderer, zone);
    const glm::mat4 vp(1);
    const glm::vec3 eye(0);
    plants.prewarm(vp, eye);
    const auto uploads = trace.next;
    REQUIRE(trace.vertices.size() >= 4);
    const auto& tip = trace.vertices[2];
    CHECK(trace.vertices[0].sky < 0);
    CHECK(tip.sky == doctest::Approx(3.14159265f));
    CHECK(tip.nx == doctest::Approx(std::cos(0.7f) * 2.4f));
    CHECK(tip.ny == doctest::Approx(std::sin(0.7f) * 2.4f));
    const FlyCamera camera;
    SceneOptions options;
    options.shadow_size = 512;
    SceneLighting light;
    light.light = glm::vec4(1.0f);
    PortableEffects effects;
    const auto projection = scene_projection(camera, 640, 360, 1200);
    for (float storm : {0.0f, 1.0f}) {
        std::vector<rhi::Draw> draws;
        CHECK(plants.append(draws, vp, eye) == 1);
        REQUIRE(plants.draw_bounds().size() == 1);
        CHECK(plants.draw_bounds()[0].max.x >= tip.x + std::abs(tip.nx));
        CHECK(plants.draw_bounds()[0].max.y >= tip.y + std::abs(tip.ny));
        const auto* fx = effects.compose(draws, scene, 0, camera, projection, 640, 360, 4098.5,
                                         options, light, {}, {}, storm, plants.draw_bounds());
        REQUIRE(draws.size() == 1);
        CHECK(fx->shadow_count == 0);
        const auto wind = wind_at(4098.5, storm);
        CHECK(draws[0].light[0] == wind.x);
        CHECK(draws[0].light[1] == wind.y);
        CHECK(draws[0].light[2] == wind.z);
        CHECK(draws[0].light[3] == wind.w);
        CHECK(draws[0].light[4] == 2.5f);
        CHECK(draws[0].light[5] == -1.0f);
        CHECK(trace.next == uploads);
    }
}

TEST_CASE("Portable foliage: dense tiles preserve every patch before adding side shoots") {
    Trace trace;
    auto renderer = trace.renderer();
    assets::Zone zone;
    auto& flora = zone.flora;
    flora.tile_size = assets::kZoneFloraTile;
    flora.tiles.push_back({glm::vec2(0), 0, 600});
    assets::FloraInstance patch;
    patch.definition = assets::kLawnDefinition;
    patch.width = assets::kLawnCell;
    flora.instances.assign(600, patch);
    PortableFoliage plants(renderer, zone);
    const glm::mat4 vp(1);
    const glm::vec3 eye(0);
    plants.prewarm(vp, eye);
    std::vector<rhi::Draw> draws;
    CHECK(plants.append(draws, vp, eye) == 600);
    REQUIRE(draws.size() == 1);
    CHECK(draws[0].index_count == 600 * lawn_lod_blades(0) * 3);
}

TEST_CASE("Portable foliage: generated lawn regrows only where server cover changes") {
    Trace trace;
    auto renderer = trace.renderer();
    assets::Zone zone;
    auto& ground = zone.terrain.emplace_back();
    for (const auto p : {glm::vec3(0), glm::vec3(48, 0, 0), glm::vec3(48, 48, 0), glm::vec3(0, 48, 0)}) {
        auto& vertex = ground.vertices.emplace_back();
        vertex.position = p;
        vertex.normal = {0, 0, 1};
    }
    ground.indices = {0, 1, 2, 0, 2, 3};
    ground.materials.emplace_back().frames = {"grass.bmp"};
    ground.parts.push_back({0, 6, 0, true});
    auto& flora = zone.flora;
    const auto rules = assets::parse_zone_flora_rules("ground grass* 0 lawn\n");
    flora.grower = std::make_shared<assets::ZoneFloraGrower>(zone, rules, flora.definitions, assets::GroundTextures{});
    flora.tile_size = assets::kZoneFloraTile;
    // Only the tile at the origin is in view. Keep the grower's tile indices.
    for (const auto& lo : flora.grower->tiles())
        flora.tiles.push_back({lo == glm::vec2(0) ? lo : glm::vec2(2000), 0, 0});
    PortableFoliage plants(renderer, zone);
    std::vector<rhi::Draw> draws;
    glm::mat4 vp(1);
    vp[0][0] = vp[1][1] = 0.02f;
    const glm::vec3 eye(0);
    plants.append(draws, vp, eye);
    plants.wait_idle();
    const auto patches = plants.append(draws, vp, eye);
    REQUIRE(patches > 0);
    plants.set_cover([](glm::vec2, glm::vec2) { return [](const glm::vec3&) { return true; }; });
    plants.regrow(glm::vec2(500), glm::vec2(510));
    draws.clear();
    CHECK(plants.append(draws, vp, eye) == patches);
    plants.wait_idle();
    draws.clear();
    CHECK(plants.append(draws, vp, eye) == patches);
    plants.regrow(glm::vec2(0), glm::vec2(5));
    draws.clear();
    CHECK(plants.append(draws, vp, eye) == patches);
    plants.wait_idle();
    draws.clear();
    CHECK(plants.append(draws, vp, eye) == 0);
    CHECK(draws.empty());
    CHECK(trace.live == 1);
}

TEST_CASE("Portable foliage: offline prewarming settles more tiles than a frame can upload") {
    Trace trace;
    auto renderer = trace.renderer();
    assets::Zone zone;
    auto& flora = zone.flora;
    flora.definitions.emplace_back();
    flora.tile_size = 32;
    for (std::uint32_t i = 0; i < 8; ++i) {
        const auto x = static_cast<float>(i) * flora.tile_size;
        flora.tiles.push_back({glm::vec2(x, 0), i, 1});
        flora.instances.emplace_back().position = {x, 0, 0};
    }
    PortableFoliage plants(renderer, zone);
    glm::mat4 vp(1);
    vp[0][0] = 1.0f / 256.0f;
    const glm::vec3 eye(0);
    std::vector<rhi::Draw> draws;
    plants.append(draws, vp, glm::vec3(200, 0, 0)); // Old jobs can still be in progress.
    plants.prewarm(vp, eye);
    CHECK(trace.live == 17); // White and eight vertex/index pairs.
    const auto uploads = trace.next;
    plants.prewarm(vp, eye);
    CHECK(plants.append(draws, vp, eye) == 8);
    CHECK(draws.size() == 8);
    REQUIRE(plants.draw_bounds().size() == draws.size());
    for (std::size_t i = 0; i < draws.size(); ++i)
        CHECK(plants.draw_bounds()[i].min.x == static_cast<float>(i) * flora.tile_size - 0.5f);
    CHECK(trace.next == uploads);
    plants.prewarm(vp, glm::vec3(0, 0, std::numeric_limits<float>::quiet_NaN()));
    CHECK(trace.next == uploads);
}

TEST_CASE("Portable foliage: spread dense uploads over frames, keeping the previous mesh while waiting") {
    Trace trace;
    auto renderer = trace.renderer();
    assets::Zone zone;
    auto& flora = zone.flora;
    flora.definitions.emplace_back();
    flora.tile_size = 0.5f;
    for (std::uint32_t i = 0; i < 2; ++i) {
        const float x = static_cast<float>(i) * flora.tile_size;
        flora.tiles.push_back({glm::vec2(x, 0), i * 8200, 8200});
        assets::FloraInstance plant;
        plant.position.x = x;
        flora.instances.insert(flora.instances.end(), 8200, plant);
    }
    PortableFoliage plants(renderer, zone);
    const glm::vec3 eye(0);
    const glm::mat4 vp(1);
    std::vector<rhi::Draw> draws;
    plants.append(draws, vp, eye);
    plants.wait_idle();
    CHECK(plants.append(draws, vp, eye) == 8200);
    draws.clear();
    CHECK(plants.append(draws, vp, eye) == 16400);
    REQUIRE(draws.size() == 2);
    const auto first = draws[0].vertices.id, second = draws[1].vertices.id;
    plants.regrow(glm::vec2(0), glm::vec2(1));
    draws.clear();
    plants.append(draws, vp, eye);
    plants.wait_idle();
    draws.clear();
    CHECK(plants.append(draws, vp, eye) == 16400);
    REQUIRE(draws.size() == 2);
    CHECK(draws[0].vertices.id != first);
    CHECK(draws[1].vertices.id == second);
    draws.clear();
    CHECK(plants.append(draws, vp, eye) == 16400);
    REQUIRE(draws.size() == 2);
    CHECK(draws[1].vertices.id != second);
    CHECK(trace.live == 5);
}
