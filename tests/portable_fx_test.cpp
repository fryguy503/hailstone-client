#include <doctest/doctest.h>

#include <array>
#include <cstring>
#include <fstream>

#include <glm/gtc/matrix_transform.hpp>

#include "app/spell_bolts.h"
#include "assets/zone_fires.h"
#include "core/game_dir.h"
#include "render/fx_geometry.h"
#include "render/lighting_plus.h"
#include "render/portable_fx.h"
#include "render/renderer.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::render;

namespace hailstone::test {

struct PortableTrace {
    int alive = 0;
    std::uint64_t next = 1;
    std::vector<render::rhi::Vertex> vertices;
    render::rhi::Device device{
        this,
        [](void* self, render::rhi::BufferKind kind, const void* data, std::uint64_t bytes, render::rhi::Error&) {
            auto& trace = *static_cast<PortableTrace*>(self);
            if (kind == render::rhi::BufferKind::Vertex || kind == render::rhi::BufferKind::FrameVertex) {
                trace.vertices.resize(static_cast<std::size_t>(bytes / sizeof(render::rhi::Vertex)));
                std::memcpy(trace.vertices.data(), data, static_cast<std::size_t>(bytes));
            }
            ++trace.alive;
            return render::rhi::Buffer{trace.next++};
        },
        [](void* self, std::uint32_t, std::uint32_t, const std::uint8_t*, render::rhi::Error&) {
            auto& trace = *static_cast<PortableTrace*>(self);
            ++trace.alive;
            return render::rhi::Texture{trace.next++};
        },
        [](void* self, render::rhi::Buffer) { --static_cast<PortableTrace*>(self)->alive; },
        [](void* self, render::rhi::Texture) { --static_cast<PortableTrace*>(self)->alive; },
        [](void*, const render::rhi::Frame&, render::rhi::Error&) { return render::rhi::Status::Ok; }
    };
    render::Renderer renderer() {
        constexpr render::rhi::Backend backend{render::rhi::kVersion, "test", "effects",
            [](const render::rhi::DeviceOptions& opts, render::rhi::Error&) {
                return &static_cast<PortableTrace*>(opts.sdl_window)->device;
            },
            [](render::rhi::Device*) {}};
        return render::Renderer(backend, {.sdl_window = this});
    }
};

} // namespace hailstone::test

namespace {
constexpr float clear[4]{};
constexpr rhi::Effects effects{};
} // namespace

TEST_CASE("Portable fire culls by view and reach, keeps magic tints and shares a frame with spells") {
    test::PortableTrace trace;
    auto renderer = trace.renderer();
    const glm::mat4 vp(1.0f);
    const glm::vec3 camera(0, -2, 0);
    std::vector<rhi::Draw> draws;
    {
        PortableFx fx(renderer);
        std::vector<FireSource> fires;
        fx.append_fires(draws, vp, camera, fires);
        CHECK(draws.empty());
        CHECK(trace.alive == 0);
        add_fire_sources({{0, 0, 0}, 1.0f, 2.0f, assets::FlameHue::Blue}, fires);
        add_fire_sources({{10, 0, 0}, 1.0f, 2.0f}, fires);
        add_fire_sources({{0, 0, 0}, 0.0f, 2.0f}, fires);
        fx.append_fires(draws, vp, camera, fires, 1.0f);
        CHECK(draws.empty());
        fx.append_fires(draws, vp, camera, fires, 20.0f);
        REQUIRE(draws.size() == 1);
        CHECK(draws[0].light[15] == 11.0f);
        CHECK(draws[0].blend == rhi::Blend::Additive);
        CHECK(draws[0].index_count == 6);
        REQUIRE(trace.vertices.size() == 4);
        const auto& corner = trace.vertices.front();
        CHECK(corner.x == doctest::Approx(-0.7));
        CHECK(corner.y == doctest::Approx(-0.3));
        CHECK(corner.z == doctest::Approx(-0.2));
        CHECK(corner.b > corner.g);
        CHECK(corner.g > corner.r);
        CHECK(corner.a == 255);
        CHECK(corner.nx == -1.4f);
        CHECK(corner.ny == -0.1f);
        CHECK(trace.vertices.back().ny == 1.7f);

        std::array<SpellFxPiece, 6> pieces{};
        for (std::size_t i = 0; i < pieces.size(); ++i) {
            auto& p = pieces[i];
            p.kind = static_cast<SpellFxPiece::Kind>(i);
            p.a = {0.5f, 0, 0};
            p.b = {-0.5f, 0, 0};
            p.element = static_cast<std::uint8_t>(game::SpellElement::Cold);
            p.age = 0.5f;
        }
        fx.append_spells(draws, vp, camera, pieces);
        REQUIRE(draws.size() == 2);
        CHECK(draws[1].blend == rhi::Blend::Additive);
        CHECK(draws[1].light[15] == 12);
        CHECK(draws[1].index_count == 36);
        CHECK(draws[1].vertices.id != draws[0].vertices.id);
        REQUIRE(trace.vertices.size() == 24);
        for (std::size_t i = 0; i < pieces.size(); ++i) {
            CHECK(trace.vertices[i * 4].r == i);
            CHECK(trace.vertices[i * 4].g == 1);
            CHECK(trace.vertices[i * 4].b == 128);
        }
        CHECK(trace.vertices[16].z == doctest::Approx(0.3)); // Ring raised above ground.
        CHECK(trace.vertices[20].sky == 1.0f); // Beam length.
        CHECK(renderer.present(20, 20, draws, clear, {}, &effects));
        const auto indices = draws.front().indices.id;
        draws.clear();
        fx.append_fires(draws, vp, camera, fires);
        REQUIRE(draws.size() == 1);
        CHECK(draws[0].indices.id == indices);
        CHECK(renderer.present(20, 20, draws, clear, {}, &effects));
    }
    CHECK(trace.alive == 0);
}

TEST_CASE("Portable fire: looking down at the water, a torch above it out of view stays in its reflection") {
    test::PortableTrace trace;
    auto renderer = trace.renderer();
    // The eye over the water (height 0), looking down; a torch above and behind it, out of the camera's view.
    const glm::vec3 eye(0.0f, 0.0f, 10.0f);
    const auto vp = glm::perspective(glm::radians(60.0f), 1.0f, 1.0f, 1000.0f) *
                    glm::lookAt(eye, eye + glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(1.0f, 0.0f, 0.0f));
    std::vector<FireSource> fires;
    add_fire_sources({{3, 0, 25}, 1.0f, 2.0f}, fires);
    PortableFx fx(renderer);
    std::vector<rhi::Draw> draws;
    fx.append_fires(draws, vp, eye, fires);
    CHECK(draws.empty()); // the camera's view alone: none
    const PortableFx::Mirror mirror{vp * water_reflection(0.0f), 0.0f};
    fx.append_fires(draws, vp, eye, fires, 1500.0f, &mirror);
    REQUIRE(draws.size() == 1);
    CHECK(draws[0].light[15] == 11.0f); // the one draw PortableEffects::compose copies into the reflection
    CHECK(draws[0].index_count == 6);
}

TEST_CASE("Fire pass: the flames in view, and those the water's reflection takes") {
    const glm::vec3 eye(0.0f, 0.0f, 10.0f);
    const auto vp = glm::perspective(glm::radians(60.0f), 1.0f, 1.0f, 1000.0f) *
                    glm::lookAt(eye, eye + glm::vec3(1, 0, 0), glm::vec3(0, 0, 1));
    const auto at = [](glm::vec3 base) {
        FireSource f;
        f.base = base;
        f.height = 2.0f;
        f.width = 1.0f;
        return f;
    };
    CHECK(fire_in_view(at({50, 0, 0}), vp, eye, 1500.0f));
    CHECK_FALSE(fire_in_view(at({50, 0, 0}), vp, eye, 40.0f)); // past the range
    CHECK_FALSE(fire_in_view(at({-50, 0, 10}), vp, eye, 1500.0f)); // well behind the eye
    CHECK(fire_in_view(at({-1, 0, 10}), vp, eye, 1500.0f)); // just behind, its quad reaching past the eye

    // A torch on a wall above the water (one of freeporttemple's), and flames lower down.
    CHECK(fire_reflected(at({767.0f, -54.0f, -28.0f}), -53.5f));
    CHECK(fire_reflected(at({0, 0, -55.0f}), -53.5f)); // its foot under, its tongues above: fire.frag cuts the rest
    CHECK_FALSE(fire_reflected(at({0, 0, -58.0f}), -53.5f)); // wholly under the surface
}

TEST_CASE("Portable spell bolt viewer launches a server missile locally, lights its flight and repeats") {
    test::ScratchDir scratch("bolt_viewer");
    {
        std::ofstream file(scratch.path() / "spells_us.txt", std::ios::binary);
        REQUIRE(file.good());
        // Synthetic direct damage, target type 1 (a bolt the server normally throws).
        file << "123^Test Lightning";
        for (int i = 2; i < 237; ++i) file << '^' << (i == 20 ? -20 : i == 98 ? 1 : 0);
        file << '\n';
    }
    GameDir folder(scratch.path());
    test::PortableTrace trace;
    auto renderer = trace.renderer();
    app::SpellBolts bolts(renderer, {});
    CHECK_FALSE(bolts.set_viewer_spell(folder, 124));
    REQUIRE(bolts.set_viewer_spell(folder, 123));
    const glm::vec3 eye(0), forward(1, 0, 0);
    bolts.update_viewer(eye, forward, 0.0);
    bolts.update_viewer(eye, forward, 0.08);
    const auto& projectiles = bolts.projectiles().projectiles();
    REQUIRE(projectiles.size() == 1);
    CHECK_FALSE(projectiles.front().style.server_missile);
    CHECK(projectiles.front().style.element == game::SpellElement::Lightning);
    CHECK(projectiles.front().origin == glm::vec3(14, 6, -3));
    CHECK(projectiles.front().aim == glm::vec3(75, -8, -2));
    REQUIRE(bolts.lights(6, eye).size() == 1);
    std::vector<rhi::Draw> draws;
    bolts.append(draws, glm::mat4(1), eye);
    REQUIRE(draws.size() == 1);
    CHECK(draws[0].index_count >= 12); // Orb and beam, plus sparks.
    CHECK(renderer.present(20, 20, draws, clear, {}, &effects));
    const auto id = projectiles.front().id;
    bolts.hide(std::span(&id, 1));
    CHECK(bolts.lights(6, eye).empty());
    draws.clear();
    bolts.append(draws, glm::mat4(1), eye);
    CHECK(draws.empty());
    bolts.update_viewer(eye, forward, 0.3);
    bolts.update_viewer(eye, forward, 2.49);
    CHECK(projectiles.empty());
    bolts.update_viewer(eye, forward, 2.5);
    REQUIRE(projectiles.size() == 1);
    CHECK(projectiles.front().id != id);
    bolts.clear();
    CHECK(projectiles.empty());
    CHECK(bolts.lights(6, eye).empty());
}
