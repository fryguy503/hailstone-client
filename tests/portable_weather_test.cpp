#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

#include "render/portable_weather.h"
#include "render/renderer.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

// Read back the CPU-expanded quads at the renderer boundary without a window or graphics driver.
struct WeatherTrace {
    std::vector<rhi::Vertex> vertices;
    std::uint64_t serial = 0;
    int alive = 0;

    static rhi::Device* create(const rhi::DeviceOptions& options, rhi::Error&) {
        return new rhi::Device{
            options.sdl_window,
            [](void* self, rhi::BufferKind kind, const void* data, std::uint64_t bytes, rhi::Error&) {
                auto& trace = *static_cast<WeatherTrace*>(self);
                if (kind == rhi::BufferKind::Vertex) {
                    trace.vertices.resize(static_cast<std::size_t>(bytes / sizeof(rhi::Vertex)));
                    std::memcpy(trace.vertices.data(), data, static_cast<std::size_t>(bytes));
                }
                ++trace.alive;
                return rhi::Buffer{++trace.serial};
            },
            [](void* self, std::uint32_t, std::uint32_t, const std::uint8_t*, rhi::Error&) {
                auto& trace = *static_cast<WeatherTrace*>(self);
                ++trace.alive;
                return rhi::Texture{++trace.serial};
            },
            [](void* self, rhi::Buffer) { --static_cast<WeatherTrace*>(self)->alive; },
            [](void* self, rhi::Texture) { --static_cast<WeatherTrace*>(self)->alive; },
            [](void*, const rhi::Frame&, rhi::Error&) { return rhi::Status::Ok; }
        };
    }

    Renderer renderer() {
        const rhi::Backend backend{rhi::kAbi, sizeof(rhi::Backend), "weather", create,
                                   [](rhi::Device* device) { delete device; }, rhi::Surface::Native};
        rhi::DeviceOptions options{};
        options.sdl_window = this;
        return Renderer(RendererModule::builtin(backend, "weather"), options);
    }
};

} // namespace

TEST_CASE("Portable precipitation follows the field's orientation, atlas, sky colour and near cutoff") {
    WeatherTrace trace;
    auto renderer = trace.renderer();
    game::PrecipitationField field(1);
    game::PrecipitationDefinitions defs;
    auto& drop = defs.kinds[0].falling.emplace_back();
    drop.orientation = 1;
    drop.width = 0.01f;
    drop.height = 1.0f;
    drop.max_speed = 100.0f;
    drop.acceleration = 100.0f;
    drop.frames = 16;
    drop.rate = 5.0f;
    auto& splash = defs.kinds[0].splashing.emplace_back();
    splash.orientation = 2;
    splash.width = 4.0f;
    splash.height = 2.0f;
    splash.chance = 1.0f;
    game::PrecipitationField::Frame f;
    f.seconds = f.intensity = 1;
    f.colours = {0x80203040u, 0x80203040u};
    f.random = [] { return 0x4000; };

    SUBCASE("Upright rain") {}
    SUBCASE("Facing snow") {
        drop.orientation = 0;
        drop.height = 0.01f;
    }
    SUBCASE("Flat splash") {
        f.ground = [](const glm::vec3&, const glm::vec3&, bool back) -> std::optional<game::PrecipitationHit> {
            if (back) return std::nullopt;
            return game::PrecipitationHit{0.75f, 1.0f};
        };
    }
    const bool flat = static_cast<bool>(f.ground);
    const bool upright = drop.orientation == 1;
    field.set_definitions(std::move(defs));
    field.set_kind(0);
    field.update(f);
    REQUIRE(field.active().size() == 1);
    const auto& p = field.particles()[field.active()[0]];
    const auto eye = p.position - glm::vec3(100, 0, 0);
    const glm::vec3 forward(1, 0, 0);
    {
        PortableWeather weather(renderer);
        std::vector<rhi::Draw> draws;
        weather.append(draws, glm::mat4(1), eye, forward, 0.01f, field, 1.0f, kModernPrecipitation);
        REQUIRE(draws.size() == 1);
        CHECK(draws.front().index_count == 6);
        CHECK(draws.front().blend == rhi::Blend::Alpha);
        CHECK(renderer.has_texture(draws.front().texture));
        REQUIRE(trace.vertices.size() == 4);
        const auto& a = trace.vertices[0];
        const auto& b = trace.vertices[2];
        CHECK(a.r == 32);
        CHECK(a.g == 48);
        CHECK(a.b == 64);
        CHECK(a.a == 128);
        if (flat) {
            REQUIRE(p.state == game::PrecipitationParticle::Splashing);
            CHECK(b.x - a.x == doctest::Approx(4));
            CHECK(b.y - a.y == doctest::Approx(2));
            CHECK(a.z == b.z);
        } else {
            CHECK(a.u == doctest::Approx(0.25));
            CHECK(a.v == doctest::Approx(0.5));
            CHECK(b.u == doctest::Approx(0.5));
            CHECK(b.v == doctest::Approx(0.25));
            CHECK(b.z - a.z == doctest::Approx(upright ? 8.0f : 2.5f));
            CHECK(std::abs(b.y - a.y) == doctest::Approx(upright ? 1.5f : 2.5f));
        }
        draws.clear();
        weather.append(draws, glm::mat4(1), p.position - 2.5f * forward, forward, 0.01f, field);
        CHECK(draws.empty());
        CHECK(trace.alive == 2); // The atlas fallback and immutable quad index buffer.
    }
    CHECK(trace.alive == 0);
}
