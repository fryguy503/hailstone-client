#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <span>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/sky.h"
#include "core/game_dir.h"
#include "core/png_write.h"
#include "render/portable_sky.h"
#include "render/renderer.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

struct SkyTrace {
    int alive = 0;
    std::uint64_t serial = 0;
    std::vector<rhi::Vertex> vertices;
    rhi::Device device{
        this,
        [](void* self, rhi::BufferKind kind, const void* data, std::uint64_t bytes, rhi::Error&) {
            auto& trace = *static_cast<SkyTrace*>(self);
            if (kind == rhi::BufferKind::Vertex) {
                trace.vertices.resize(static_cast<std::size_t>(bytes / sizeof(rhi::Vertex)));
                std::memcpy(trace.vertices.data(), data, static_cast<std::size_t>(bytes));
            }
            ++trace.alive;
            return rhi::Buffer{++trace.serial};
        },
        [](void* self, std::uint32_t, std::uint32_t, const std::uint8_t*, rhi::Error&) {
            auto& trace = *static_cast<SkyTrace*>(self);
            ++trace.alive;
            return rhi::Texture{++trace.serial};
        },
        [](void* self, rhi::Buffer) { --static_cast<SkyTrace*>(self)->alive; },
        [](void* self, rhi::Texture) { --static_cast<SkyTrace*>(self)->alive; },
        [](void*, const rhi::Frame&, rhi::Error&) { return rhi::Status::Ok; }
    };

    Renderer renderer() {
        constexpr rhi::Backend backend{rhi::kVersion, "test", "sky",
            [](const rhi::DeviceOptions& opts, rhi::Error&) { return &static_cast<SkyTrace*>(opts.sdl_window)->device; },
            [](rhi::Device*) {}};
        return Renderer(backend, {.sdl_window = this});
    }
};

assets::Mesh triangle(std::uint32_t method) {
    assets::Mesh mesh;
    mesh.vertices.resize(3);
    mesh.vertices[0].position = {0, 0, 1};
    mesh.vertices[1].position = {1, 0, 0};
    mesh.vertices[2].position = {0, 1, 0};
    mesh.indices = {0, 1, 2};
    mesh.parts.push_back({0, 3, 0});
    mesh.materials.emplace_back().raw_render_method = method;
    return mesh;
}

} // namespace

TEST_CASE("Portable sky stays at far depth and follows time, weather and camera rotation") {
    SkyTrace trace;
    auto renderer = trace.renderer();
    assets::Sky sky;
    sky.dome.emplace().mesh = triangle(0x8000000fu);
    sky.dome->color_entry = {0, 1, 16};
    sky.bodies = triangle(0x80000010u);
    sky.clouds.emplace().mesh = triangle(0x8000000du);
    const glm::mat4 proj(1.0f);
    const auto view = glm::translate(glm::mat4(1), glm::vec3(100, 200, 300));
    std::vector<rhi::Draw> draws;
    constexpr float clear[4]{};
    {
        PortableSky layers(renderer, sky);
        layers.append(draws, proj, view, 12, 0.0);
        REQUIRE(draws.size() == 3);
        CHECK(draws[0].blend == rhi::Blend::Alpha);
        CHECK(draws[1].blend == rhi::Blend::Additive);
        CHECK(draws[2].blend == rhi::Blend::Opaque);
        // At the far plane, each layer a little nearer than the one before (no ties between them).
        float previous = 1.0f;
        for (const auto& draw : draws) {
            CHECK(draw.transform[12] == 0);
            CHECK(draw.transform[13] == 0);
            float scale = 1.0f;
            for (int i = 12; i >= 0; i -= 4)
                if (draw.transform[i + 3] != 0.0f) scale = draw.transform[i + 2] / draw.transform[i + 3];
            CHECK(scale < previous);
            CHECK(scale > 0.9999f);
            for (int i = 0; i < 16; i += 4) CHECK(draw.transform[i + 2] == doctest::Approx(draw.transform[i + 3] * scale));
            previous = scale;
        }
        CHECK(draws[1].transform[5] == doctest::Approx(-1.0f));
        REQUIRE(trace.vertices.size() == 9);
        CHECK(trace.vertices[0].r == std::lround(assets::sky_color(14, 0).r * 255));
        CHECK(trace.vertices[1].g == std::lround(assets::sky_color(14, 1).g * 255));
        CHECK(trace.vertices[2].b == std::lround(assets::sky_color(14, 16).b * 255));
        CHECK(trace.vertices[0].a == 128);
        CHECK(trace.vertices[3].r == 255);
        CHECK(renderer.present(100, 100, draws, clear));
        const auto day_buffer = draws.front().vertices.id;

        draws.clear();
        const auto turned = glm::rotate(view, 1.0f, glm::vec3(0, 0, 1));
        layers.append(draws, proj, turned, 13, 1.0);
        REQUIRE(draws.size() == 3);
        CHECK(draws.front().vertices.id == day_buffer);
        CHECK(draws.front().transform[0] == doctest::Approx(std::cos(1.0f)));
        CHECK(renderer.present(100, 100, draws, clear));

        draws.clear();
        layers.append(draws, proj, view, 24, 2.0);
        REQUIRE(draws.size() == 3);
        CHECK(draws.front().vertices.id != day_buffer);
        CHECK(draws[1].transform[5] == doctest::Approx(1.0f));
        CHECK(trace.vertices[0].r == std::lround(assets::sky_color(44, 0).r * 255));
        CHECK(renderer.present(100, 100, draws, clear));

        draws.clear();
        layers.append(draws, proj, view, 12, 3.0, 1.0f);
        CHECK(trace.vertices[3].r < 100);
        CHECK(renderer.present(100, 100, draws, clear));
    }
    CHECK(trace.alive == 0);
}

TEST_CASE("Portable sky skips invisible and invalid layer geometry without leaking uploads") {
    SkyTrace trace;
    auto renderer = trace.renderer();
    assets::Sky sky;
    auto& dome = sky.dome.emplace().mesh;
    dome = triangle(0x8000000du);
    dome.indices[2] = 3;
    dome.parts.push_back({1, 3, 0});
    dome.parts.push_back({0, 3, 42});
    sky.bodies = triangle(0x80000010u);
    sky.bodies->materials[0].blend = assets::BlendMode::Invisible;
    PortableSky layers(renderer, sky);
    std::vector<rhi::Draw> draws;
    layers.append(draws, glm::mat4(1), glm::mat4(1), 12, 0.0);
    CHECK(draws.empty());
    CHECK(trace.alive == 0);
}

TEST_CASE("Portable sky moves the zone weather patches as one batch and reuses their index buffer") {
    test::ScratchDir scratch("portable_sky");
    const auto folder = scratch.path() / "Resources" / "Sky";
    // The game texture decoder detects image formats by signature.
    constexpr std::uint32_t white = 0xffffffffu;
    REQUIRE(write_png_rgba(folder / "Cloud-wisp.dds", std::as_bytes(std::span(&white, 1)), 1, 1));
    std::ofstream(folder / "sky.ini") << "[SkySetting-test]\nDefaultWeather=summer\n";
    std::ofstream(folder / "weather.ini")
        << "[WeatherPattern-summer]\nCloud0=thin\n[Cloud-thin]\nTexture=wisp\nDesiredCount=2\n"
           "SizeMin=0.25\nSizeMax=0.25\nVelocityMin=0.001\nVelocityMax=0.001\nSubdivisionX=2\n";
    GameDir game(scratch.path());
    SkyTrace trace;
    auto renderer = trace.renderer();
    constexpr float clear[4]{};
    std::vector<rhi::Draw> draws;
    {
        PortableSky layers(renderer, {}, &game, "test");
        layers.set_time_scale(2.0f);
        layers.append(draws, glm::mat4(1), glm::mat4(1), 12, 0.0);
        REQUIRE(draws.size() == 1);
        CHECK(draws[0].blend == rhi::Blend::Alpha);
        CHECK(draws[0].index_count == 24);
        REQUIRE(trace.vertices.size() == 24);
        const auto first = trace.vertices[0];
        const auto indices = draws[0].indices.id;
        CHECK(renderer.present(100, 100, draws, clear));

        draws.clear();
        layers.append(draws, glm::mat4(1), glm::mat4(1), 24, 0.25);
        REQUIRE(draws.size() == 1);
        CHECK(draws[0].indices.id == indices);
        REQUIRE(trace.vertices.size() == 24);
        CHECK(trace.vertices[0].r < first.r);
        CHECK(trace.vertices[0].x == doctest::Approx(first.x * std::cos(0.5f) - first.z * std::sin(0.5f)));
        CHECK(renderer.present(100, 100, draws, clear));
    }
    CHECK(trace.alive == 0);
}
