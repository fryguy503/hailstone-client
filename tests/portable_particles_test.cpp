#include <doctest/doctest.h>

#include <atomic>
#include <cstring>
#include <optional>
#include <thread>
#include <vector>

#include "app/spell_particles.h"
#include "core/byte_io.h"
#include "core/game_dir.h"
#include "game/particles.h"
#include "render/portable_particles.h"
#include "render/renderer.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

struct ParticleTrace {
    int alive = 0;
    std::uint64_t next = 1;
    std::vector<rhi::Vertex> vertices;
    rhi::Device device{
        this,
        [](void* self, rhi::BufferKind kind, const void* data, std::uint64_t bytes, rhi::Error&) {
            auto& trace = *static_cast<ParticleTrace*>(self);
            if (kind == rhi::BufferKind::Vertex) {
                trace.vertices.resize(static_cast<std::size_t>(bytes / sizeof(rhi::Vertex)));
                std::memcpy(trace.vertices.data(), data, static_cast<std::size_t>(bytes));
            }
            ++trace.alive;
            return rhi::Buffer{trace.next++};
        },
        [](void* self, std::uint32_t, std::uint32_t, const std::uint8_t*, rhi::Error&) {
            auto& trace = *static_cast<ParticleTrace*>(self);
            ++trace.alive;
            return rhi::Texture{trace.next++};
        },
        [](void* self, rhi::Buffer) { --static_cast<ParticleTrace*>(self)->alive; },
        [](void* self, rhi::Texture) { --static_cast<ParticleTrace*>(self)->alive; },
        [](void*, const rhi::Frame&, rhi::Error&) { return rhi::Status::Ok; }
    };
    Renderer renderer() {
        constexpr rhi::Backend backend{rhi::kAbi, sizeof(rhi::Backend), "particles",
            [](const rhi::DeviceOptions& opts, rhi::Error&) {
                return &static_cast<ParticleTrace*>(opts.sdl_window)->device;
            },
            [](rhi::Device*) {}, rhi::Surface::Native};
        return Renderer(RendererModule::builtin(backend, "particles"), {.sdl_window = this});
    }
};

std::optional<std::vector<std::byte>> image(const std::string& name) {
    if (name == "missing.tga") return std::nullopt;
    ByteWriter data;
    data.zeros(2);
    data.le<std::uint8_t>(2); // Truecolour TGA.
    data.zeros(9);
    data.le<std::uint16_t>(4);
    data.le<std::uint16_t>(4);
    data.le<std::uint8_t>(32);
    data.le<std::uint8_t>(8);
    for (int i = 0; i < 16; ++i) {
        data.le<std::uint8_t>(0);
        data.le<std::uint8_t>(0);
        data.le<std::uint8_t>(255);
        data.le<std::uint8_t>(255);
    }
    return data.take();
}

glm::mat4 projection() {
    glm::mat4 vp(1.0f);
    vp[2][2] = -0.001f;
    return vp;
}
constexpr float clear[4]{};

} // namespace

TEST_CASE("Portable particles stream textures off thread, animate sheets and sort HDR quads") {
    GameDir game;
    ParticleTrace trace;
    auto renderer = trace.renderer();
    game::ParticleSystem system;
    assets::EmitterDefinition spark;
    spark.texture = "SPARK.tga";
    spark.additive = 1;
    spark.frames = 4;
    spark.depth_offset = 1;
    const auto a = system.add_definition(spark);
    assets::EmitterDefinition dust;
    dust.texture_frames = {"missing.tga", "dust.tga"};
    const auto b = system.add_definition(dust);
    game::Particle p;
    p.position.z = -4;
    p.frame = 1;
    p.color.a = 0.5f;
    auto hidden = p;
    hidden.hidden = true;
    auto outside = p;
    outside.position.x = 10;
    system.set_still(1, a, std::vector<game::Particle>{p, p, hidden, outside});
    p.position.z = -8;
    auto missing = p;
    missing.frame = 0;
    system.set_still(2, b, std::vector<game::Particle>{p, missing});

    const auto main_thread = std::this_thread::get_id();
    std::atomic<int> worker_reads{0};
    {
        PortableParticles layer(renderer, game, [&](const std::string& name) {
            if (std::this_thread::get_id() != main_thread) ++worker_reads;
            return image(name);
        });
        std::vector<rhi::Draw> draws;
        layer.request_textures(system);
        layer.request_textures(system);
        layer.append(draws, projection(), glm::mat4(1), system, false);
        CHECK(draws.empty());
        layer.wait_idle();
        layer.upload_textures();
        CHECK(worker_reads.load() == 3);
        REQUIRE(layer.texture_color("Spark.tga"));
        CHECK(layer.texture_color("Spark.tga")->r == 1.0f);
        CHECK_FALSE(layer.texture_color("missing.tga"));
        layer.append(draws, projection(), glm::mat4(1), system, false);
        REQUIRE(draws.size() == 2);
        CHECK(draws[0].blend == rhi::Blend::Additive);
        CHECK(draws[0].index_count == 12);
        CHECK(draws[0].light[15] == 0);
        CHECK(draws[1].first_index == 12);
        CHECK(draws[1].blend == rhi::Blend::Alpha);
        REQUIRE(trace.vertices.size() == 12);
        CHECK(trace.vertices[0].z == -3);
        CHECK(trace.vertices[0].u == 0.5f);
        CHECK(trace.vertices[0].v < 0.5f);
        CHECK(trace.vertices[0].a == 128);
        CHECK(trace.vertices[8].v > 0.5f); // WLD's separate bitmaps invert V on non-BMP images.
        const auto index_buffer = draws[0].indices.id;
        CHECK(renderer.present(20, 20, draws, clear));

        draws.clear();
        layer.append(draws, projection(), glm::mat4(1), system, true);
        REQUIRE(draws.size() == 2);
        CHECK(draws[0].blend == rhi::Blend::Alpha);
        CHECK(draws[0].light[15] == 14);
        CHECK(draws[1].light[15] == 6);
        CHECK(draws[1].indices.id == index_buffer);
        CHECK(trace.vertices[0].z == -8);
        CHECK(renderer.present(20, 20, draws, clear));
    }
    CHECK(trace.alive == 0);
}

TEST_CASE("Portable particles keep triangle UVs and respect the classic reach limit") {
    GameDir game;
    ParticleTrace trace;
    auto renderer = trace.renderer();
    game::ParticleSystem system;
    assets::EmitterDefinition triangle;
    triangle.texture = "triangle.tga";
    triangle.billboard = game::kTriangleBillboard;
    triangle.wrap = 3;
    game::Particle p;
    p.position.z = -600;
    p.uvs[0] = {-2, 4};
    system.set_still(1, system.add_definition(triangle), std::vector<game::Particle>{p});
    PortableParticles layer(renderer, game, image);
    layer.request_textures(system);
    layer.wait_idle();
    layer.upload_textures();
    std::vector<rhi::Draw> draws;
    layer.append(draws, projection(), glm::mat4(1), system, false);
    CHECK(draws.empty());
    layer.append(draws, projection(), glm::mat4(1), system, true);
    REQUIRE(draws.size() == 1);
    REQUIRE(trace.vertices.size() == 4);
    CHECK(trace.vertices[0].u == -2);
    CHECK(trace.vertices[0].v == 4);
    CHECK(trace.vertices[3].x == trace.vertices[0].x);
    CHECK(renderer.present(20, 20, draws, clear));
}

TEST_CASE("Portable spell viewer plays the cast and impact stages at the supplied point") {
    std::vector<assets::EmitterDefinition> defs(2);
    defs[1].lifetime = 1.0f;
    std::vector<assets::SpellEffect> effects(2);
    for (auto& stage : effects[1].stages) stage.slots[0].emitter = 1;
    app::SpellParticles fx(std::move(defs), std::move(effects));
    fx.update_viewer(1, {1, 2, 3}, 0.0, 0.016f);
    REQUIRE(fx.simulation().emitters().size() == 2);
    CHECK(fx.simulation().emitters()[0].origin.z == 3);
    fx.update_viewer(1, {4, 5, 6}, 0.5, 0.016f);
    CHECK(fx.simulation().emitters().size() == 2);
    fx.clear();
    fx.update_viewer(99, {4, 5, 6}, 1.0, 0.016f);
    CHECK(fx.simulation().emitters().empty());
}
