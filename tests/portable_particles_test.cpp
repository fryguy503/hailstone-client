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
#include "render/portable_particle_frame.h"
#include "render/portable_particles.h"
#include "render/scene_lighting.h"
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
            if (kind == rhi::BufferKind::Vertex || kind == rhi::BufferKind::FrameVertex) {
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
    Renderer renderer(std::uint32_t features = 0) {
        const rhi::Backend backend{rhi::kVersion, "test", "particles",
            [](const rhi::DeviceOptions& opts, rhi::Error&) {
                return &static_cast<ParticleTrace*>(opts.sdl_window)->device;
            },
            [](rhi::Device*) {}, rhi::Surface::Native, features};
        return Renderer(backend, {.sdl_window = this});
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

TEST_CASE("Portable particles: a quad that shows nothing keeps its place inside a draw, and none trails the last") {
    GameDir game;
    ParticleTrace trace;
    auto renderer = trace.renderer();
    game::ParticleSystem system;
    assets::EmitterDefinition plain;
    plain.texture = "spark.tga";
    plain.additive = 1;
    const auto a = system.add_definition(plain);
    auto pushed = plain;
    pushed.depth_offset = 10; // pushed past the camera from 6 units away: nothing to draw
    const auto b = system.add_definition(pushed);
    game::Particle p;
    p.color.a = 1.0f;
    auto far = p, middle = p, near = p, at_eye = p;
    far.position.z = -8;
    middle.position.z = -6;
    near.position.z = -4;
    at_eye.position.z = -1; // the modern fade takes all of it
    system.set_still(1, a, std::vector<game::Particle>{far, near, at_eye});
    system.set_still(2, b, std::vector<game::Particle>{middle});
    PortableParticles layer(renderer, game, image);
    layer.request_textures(system);
    layer.wait_idle();
    layer.upload_textures();
    std::vector<rhi::Draw> draws;
    layer.append(draws, projection(), glm::mat4(1), system, true);
    REQUIRE(draws.size() == 1);
    CHECK(draws[0].first_index == 0);
    CHECK(draws[0].index_count == 18); // the far one, the empty middle, the near one
    REQUIRE(trace.vertices.size() == 12); // not the one at the eye
    CHECK(trace.vertices[0].z < trace.vertices[8].z);
    for (std::size_t i = 4; i < 8; ++i) {
        CHECK(trace.vertices[i].x == 0.0f);
        CHECK(trace.vertices[i].a == 0);
    }
    CHECK(trace.vertices[8].a > 0);
    CHECK(renderer.present(20, 20, draws, clear));
}

TEST_CASE("Portable particles: with a module that draws them, a layer's stream is deferred and built as Vulkan's") {
    GameDir game;
    ParticleTrace trace;
    auto renderer = trace.renderer(rhi::kDrawsParticles);
    REQUIRE(renderer.draws_particles());
    game::ParticleSystem system;
    assets::EmitterDefinition spark;
    spark.texture = "spark.tga";
    spark.additive = 1;
    const auto a = system.add_definition(spark);
    game::Particle p;
    p.position.z = -4;
    auto far = p;
    far.position.z = -8;
    system.set_still(1, a, std::vector<game::Particle>{p, far});
    PortableParticles layer(renderer, game, image);
    layer.request_textures(system);
    layer.wait_idle();
    layer.upload_textures();

    render::PortableParticleFrame frame;
    frame.clear();
    std::vector<rhi::Draw> draws;
    layer.append(draws, projection(), glm::mat4(1), system, false, {}, &frame);
    CHECK(draws.empty()); // nothing drawn as draws: the stream is deferred
    REQUIRE_FALSE(frame.empty());
    const auto place = [](std::size_t at) { return static_cast<std::uint32_t>(at); };

    // build asks the renderer for nothing (it runs on a worker): before prepare it has no layer's textures.
    CHECK_FALSE(frame.build(nullptr, 1.0f, nullptr, place));
    frame.prepare(); // each layer's texture table, on the renderer's thread

    // The classic quads: one additive run, the layer's textures (white, then the spark) in the frame's table.
    const auto* classic = frame.build(nullptr, 1.0f, nullptr, place);
    REQUIRE(classic);
    REQUIRE(classic->stream_count == 1);
    CHECK(classic->streams[0].draw_at == 0);
    REQUIRE(classic->streams[0].run_count == 1);
    CHECK(classic->runs[0].pass == 2);
    CHECK(classic->runs[0].count == 12);
    CHECK(classic->texture_count == 2);
    CHECK(classic->vertex_count == 12);
    const auto* vertices = static_cast<const render::ParticleVertex*>(classic->vertices);
    CHECK((vertices[0].texture & render::kParticleSlotMask) == 1u);
    CHECK(renderer.present(20, 20, draws, clear, {}, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, classic));

    // The modern stream: one run, back to front, glowing.
    render::SceneLighting lighting;
    const auto* modern = frame.build(&lighting, render::kParticleGlow, nullptr, place);
    REQUIRE(modern);
    REQUIRE(modern->run_count == 1);
    CHECK(modern->runs[0].pass == 0);
    vertices = static_cast<const render::ParticleVertex*>(modern->vertices);
    CHECK(vertices[0].position.z == doctest::Approx(-8.0f));
    CHECK(vertices[0].texture == (1u | render::kParticleAdditiveBit));
    CHECK(vertices[0].shade.r == doctest::Approx(render::kParticleGlow));

    // A new frame: nothing deferred, nothing drawn.
    frame.clear();
    CHECK(frame.empty());
    CHECK_FALSE(frame.build(nullptr, 1.0f, nullptr, place));
}

TEST_CASE("Portable particles: the spell fill budget reaches the deferred stream") {
    GameDir game;
    ParticleTrace trace;
    auto renderer = trace.renderer(rhi::kDrawsParticles);
    REQUIRE(renderer.draws_particles());
    game::ParticleSystem system;
    assets::EmitterDefinition spark;
    spark.texture = "spark.tga";
    spark.additive = 1;
    const auto a = system.add_definition(spark);
    std::vector<game::Particle> particles;
    particles.reserve(300);
    for (int i = 0; i < 300; ++i) {
        game::Particle p;
        p.position.z = -4;
        p.width = 2.0f;
        p.height = 2.0f;
        p.rank = (static_cast<float>(i) + 0.5f) / 300.0f;
        particles.push_back(p);
    }
    system.set_still(game::EmitterKey::spell(5, 7), a, std::move(particles));
    PortableParticles layer(renderer, game, image);
    layer.request_textures(system);
    layer.wait_idle();
    layer.upload_textures();

    render::PortableParticleFrame frame;
    frame.clear();
    std::vector<rhi::Draw> draws;
    SpellFill fill;
    fill.limited = true;
    fill.player = 999;
    layer.append(draws, projection(), glm::mat4(1), system, false, {}, &frame, false, fill);
    CHECK(draws.empty());
    frame.prepare();
    const auto place = [](std::size_t at) { return static_cast<std::uint32_t>(at); };
    const auto* classic = frame.build(nullptr, 1.0f, nullptr, place);
    REQUIRE(classic);
    REQUIRE(classic->stream_count == 1);
    REQUIRE(classic->streams[0].run_count == 1);
    CHECK(classic->runs[0].count == 46u * 6u);
}
