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
                if (kind == rhi::BufferKind::Vertex || kind == rhi::BufferKind::FrameVertex) {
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
        const rhi::Backend backend{rhi::kVersion, "test", "weather", create,
                                   [](rhi::Device* device) { delete device; }};
        rhi::DeviceOptions options{};
        options.sdl_window = this;
        return Renderer(backend, options);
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

TEST_CASE("Rain bodies: a drop ends at a character's top, is faint in front of one and whole elsewhere") {
    RainBodies bodies;
    bodies.begin({0, 0, 5});
    bodies.add({{20, 0, 0}, 6, 2});
    bodies.add({{500, 0, 0}, 6, 2});  // too far
    bodies.add({{10, 10, 0}, 0, 2});  // no height
    bodies.finish();
    REQUIRE(bodies.bodies().size() == 1);

    glm::vec3 at(20.5f, 0.5f, 3);
    float height = 2;
    CHECK_FALSE(bodies.clip(at, height)); // all of it inside
    at.z = 4, height = 5;
    CHECK(bodies.clip(at, height)); // its upper part is over the head
    CHECK(at.z == doctest::Approx(6));
    CHECK(height == doctest::Approx(3));
    at = {20.5f, 0.5f, 7}, height = 5;
    CHECK(bodies.clip(at, height));
    CHECK(at.z == 7);
    at = {23, 0, 3};
    CHECK(bodies.clip(at, height)); // beside it
    CHECK(at.z == 3);
    CHECK(height == 5);
    at.z = -9; // under its feet
    CHECK(bodies.clip(at, height));

    CHECK(bodies.in_front({10, 0, 2}, 5) == doctest::Approx(RainBodies::kInFront));
    CHECK(bodies.in_front({10, 5, 2}, 5) == 1.0f);   // past its side
    CHECK(bodies.in_front({10, 0, 8}, 5) == 1.0f);   // seen over its head
    CHECK(bodies.in_front({30, 0, 2}, 5) == 1.0f);   // behind it
    CHECK(bodies.in_front({-10, 0, 2}, 5) == 1.0f);  // behind the camera
    const float edge = bodies.in_front({10, 1.2f, 2}, 5);
    CHECK(edge > RainBodies::kInFront);
    CHECK(edge < 1.0f);

    bodies.begin({0, 0, 5});
    for (int i = 0; i < 100; ++i) bodies.add({{70 - 0.5f * static_cast<float>(i), 0, 0}, 6, 1});
    bodies.finish();
    CHECK(bodies.bodies().size() == RainBodies::kMost); // the nearest ones
    for (const auto& b : bodies.bodies()) CHECK(b.foot.x < 37);
    bodies.begin({0, 0, 5});
    bodies.finish();
    at = {20, 0, 3};
    CHECK(bodies.clip(at, height));
    CHECK(bodies.in_front(at, height) == 1.0f);
}

TEST_CASE("Falling drops fade in past the camera with the modern style alone") {
    CHECK(near_drop_fade(3, kModernPrecipitation.near_from, kModernPrecipitation.near_to) == 0.0f);
    CHECK(near_drop_fade(9, kModernPrecipitation.near_from, kModernPrecipitation.near_to) == doctest::Approx(0.5f));
    CHECK(near_drop_fade(50, kModernPrecipitation.near_from, kModernPrecipitation.near_to) == 1.0f);
    CHECK(near_drop_fade(3, kClassicPrecipitation.near_from, kClassicPrecipitation.near_to) == 1.0f);
}
