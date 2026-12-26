#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include <glm/ext/matrix_transform.hpp>

#include "assets/spell_effects.h"
#include "game/particles.h"
#include "render/particle_build.h"
#include "render/scene_lighting.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

// A view down -z from the origin, and a projection wide enough for the particles below (as the portable tests').
glm::mat4 projection() {
    glm::mat4 vp(1.0f);
    vp[2][2] = -0.001f;
    return vp;
}

struct Looks {
    std::vector<ParticleDefinitionLook> looks;
    // Definition d draws slot `slots[d]`, skipped where `skip[d]`.
    Looks(std::vector<std::uint32_t> slots, std::vector<bool> skip = {}) {
        for (std::size_t d = 0; d < slots.size(); ++d) {
            auto& l = looks.emplace_back();
            l.known = true;
            l.frames.push_back({slots[d], d < skip.size() && skip[d], false});
        }
    }
    ParticleStreamBuilder::Look call() {
        return [this](std::size_t d) -> const ParticleDefinitionLook& { return looks[d]; };
    }
};

ParticleVertex sentinel() {
    return ParticleVertex{glm::vec3(9.0f), glm::vec2(0.0f), glm::vec4(0.0f), 0u, glm::vec4(0.0f), glm::vec4(0.0f)};
}

bool point(const ParticleVertex* quad) {
    for (int i = 1; i < 6; ++i)
        if (quad[i].position != quad[0].position) return false;
    return true;
}

} // namespace

TEST_CASE("Particle stream: the modern stream back to front in one run, lit and glowing, the owner's base added") {
    game::ParticleSystem system;
    assets::EmitterDefinition glow;
    glow.texture = "spark.tga";
    glow.additive = 1;
    const auto a = system.add_definition(glow);
    assets::EmitterDefinition smoke;
    smoke.texture = "dust.tga";
    const auto b = system.add_definition(smoke);
    game::Particle p;
    p.position.z = -4;
    system.set_still(1, a, std::vector<game::Particle>{p});
    p.position.z = -8;
    system.set_still(2, b, std::vector<game::Particle>{p});

    SceneLighting lighting;
    lighting.params.w = 0.125f; // the light floor
    ParticleStreamScene scene;
    scene.view_proj = projection();
    scene.modern = &lighting;
    scene.glow = kParticleGlow;
    scene.texture_base = 100;
    Looks looks({3, 5});
    ParticleStreamBuilder builder;
    std::vector<ParticleVertex> out(ParticleStreamBuilder::kMaxVertices);
    std::vector<ParticleBatch> batches;
    const auto count = builder.build(scene, system, looks.call(), out.data(), batches);
    REQUIRE(count == 12);
    REQUIRE(batches.size() == 1);
    CHECK(batches[0].first == 0);
    CHECK(batches[0].count == 12);
    CHECK(batches[0].pipeline == -1);
    // The farther (the smoke) first: lit by the scene (here its floor), its own slot past the base.
    CHECK(out[0].position.z == doctest::Approx(-8.0f));
    CHECK(out[0].texture == 105u);
    CHECK(out[0].shade.r == doctest::Approx(0.125f));
    CHECK(out[0].haze.w == 1.0f);
    // Then the glow: additive, at the glow's light.
    CHECK(out[6].texture == (103u | kParticleAdditiveBit));
    CHECK(out[6].shade.r == doctest::Approx(kParticleGlow));

    // A definition whose texture is not up: its quad keeps its place as a point, drawing nothing.
    Looks pending({3, 5}, {false, true});
    CHECK(builder.build(scene, system, pending.call(), out.data(), batches) == 12);
    CHECK(point(out.data()));
    CHECK(out[0].color.a == 0.0f);
    CHECK_FALSE(point(out.data() + 6));

    // A hidden emitter is left out.
    const std::array<std::uint8_t, 2> hidden{0, 1};
    scene.hidden = hidden;
    CHECK(builder.build(scene, system, looks.call(), out.data(), batches) == 6);
    CHECK(out[0].texture == (103u | kParticleAdditiveBit));

    // Whether any shows, asked before the stream is built (the scene's split is left out where none does).
    CHECK(particles_in_view(system, scene.view_proj));
    CHECK(particles_in_view(system, scene.view_proj, hidden));
    const std::array<std::uint8_t, 2> none{1, 1};
    CHECK_FALSE(particles_in_view(system, scene.view_proj, none));
    CHECK_FALSE(particles_in_view(system, glm::translate(scene.view_proj, glm::vec3(50.0f, 0.0f, 0.0f))));
    CHECK_FALSE(particles_in_view(game::ParticleSystem{}, scene.view_proj));
    p.hidden = true;
    system.set_still(1, a, std::vector<game::Particle>{p});
    CHECK_FALSE(particles_in_view(system, scene.view_proj, std::array<std::uint8_t, 2>{0, 1}));
}

TEST_CASE("Particle stream: the classic quads by emitter, blended and additive runs, within the classic reach") {
    game::ParticleSystem system;
    assets::EmitterDefinition glow;
    glow.texture = "spark.tga";
    glow.additive = 1;
    const auto a = system.add_definition(glow);
    assets::EmitterDefinition smoke;
    smoke.texture = "dust.tga";
    const auto b = system.add_definition(smoke);
    game::Particle p;
    p.position.z = -4;
    auto near = p;
    near.position.z = -1; // nearer than the classic two units
    system.set_still(1, a, std::vector<game::Particle>{p, near});
    p.position.z = -8;
    system.set_still(2, b, std::vector<game::Particle>{p, p});

    ParticleStreamScene scene;
    scene.view_proj = projection();
    scene.glow = 1.5f;
    Looks looks({3, 5});
    ParticleStreamBuilder builder;
    std::vector<ParticleVertex> out(ParticleStreamBuilder::kMaxVertices);
    std::vector<ParticleBatch> batches;
    const auto count = builder.build(scene, system, looks.call(), out.data(), batches);
    REQUIRE(count == 18);
    REQUIRE(batches.size() == 2);
    CHECK(batches[0].first == 0);
    CHECK(batches[0].count == 6);
    CHECK(batches[0].pipeline == 1); // additive
    CHECK(batches[1].first == 6);
    CHECK(batches[1].count == 12);
    CHECK(batches[1].pipeline == 0);
    CHECK(out[0].texture == 3u); // the classic quads carry no additive bit in the scene
    CHECK(out[0].shade.r == doctest::Approx(1.5f));
    CHECK(out[6].texture == 5u);
    CHECK(out[6].shade.r == 1.0f);
}

TEST_CASE("Particle buffers: the growth rule") {
    constexpr auto kFirst = kFirstParticleVertices;
    constexpr auto kMax = ParticleStreamBuilder::kMaxVertices;
    CHECK(grown_particle_vertices(1000, 500) == 1000);
    CHECK(grown_particle_vertices(kFirst, kFirst) == kFirst);
    CHECK(grown_particle_vertices(0, 1) == kFirst);
    CHECK(grown_particle_vertices(0, kFirst) == kFirst);
    CHECK(grown_particle_vertices(kFirst, kFirst + 1) == 2 * kFirst);
    CHECK(grown_particle_vertices(2 * kFirst, 3 * kFirst) == 4 * kFirst);
    CHECK(grown_particle_vertices(0, kMax) == kMax);
    CHECK(grown_particle_vertices(0, kMax + 1) == kMax);
    CHECK(grown_particle_vertices(kMax, kMax + 1) == kMax);
}

TEST_CASE("Particle buffers: a frame's streams grow by the same rule, up to the module's limit") {
    namespace rhi = hailstone::render::rhi;
    constexpr auto kFrameMax = rhi::Particles::kMaxVertices;
    static_assert(rhi::grown_vertices(0, 1, kFrameMax) == rhi::Particles::kFirstVertices);
    CHECK(rhi::grown_vertices(0, ParticleStreamBuilder::kMaxVertices + 1, kFrameMax) ==
          rhi::Particles::kFirstVertices * 32); // past one stream's most: doubling goes on
    CHECK(rhi::grown_vertices(kFrameMax / 2 + 1, kFrameMax / 2 + 2, kFrameMax) == kFrameMax);
    CHECK(rhi::grown_vertices(kFrameMax, kFrameMax, kFrameMax) == kFrameMax);
    // The module's copy of 1,000 vertices: the first size, not the frame's most.
    CHECK(rhi::grown_vertices(0, 1000, kFrameMax) == rhi::Particles::kFirstVertices);
}

TEST_CASE("Particle stream: the room callback, asked once for the most this build can write") {
    game::ParticleSystem system;
    assets::EmitterDefinition glow;
    glow.texture = "spark.tga";
    glow.additive = 1;
    const auto a = system.add_definition(glow);
    assets::EmitterDefinition smoke;
    smoke.texture = "dust.tga";
    const auto b = system.add_definition(smoke);
    game::Particle p;
    p.position.z = -4;
    system.set_still(1, a, std::vector<game::Particle>{p, p, p});
    p.position.z = -8;
    system.set_still(2, b, std::vector<game::Particle>{p, p});

    SceneLighting lighting;
    lighting.params.w = 0.125f;
    ParticleStreamScene scene;
    scene.view_proj = projection();
    scene.modern = &lighting;
    scene.glow = kParticleGlow;
    scene.texture_base = 100;
    Looks looks({3, 5});
    ParticleStreamBuilder builder;
    std::vector<ParticleVertex> out(ParticleStreamBuilder::kMaxVertices);
    std::vector<ParticleBatch> batches;

    auto check_room = [&](const ParticleStreamScene& s) {
        const auto count = builder.build(s, system, looks.call(), out.data(), batches);
        const std::vector<ParticleBatch> pointer_batches = batches;
        const std::vector<ParticleVertex> plain(out.begin(), out.begin() + count);

        std::vector<ParticleVertex> room_out;
        std::uint32_t asked = 0;
        int calls = 0;
        auto room = [&](std::uint32_t n) -> ParticleVertex* {
            ++calls;
            asked = n;
            room_out.assign(n, sentinel());
            return room_out.data();
        };
        std::vector<ParticleBatch> room_batches;
        const auto room_count = builder.build(s, system, looks.call(), room, room_batches);
        CHECK(calls == 1);
        CHECK(asked <= ParticleStreamBuilder::kMaxVertices);
        CHECK(room_count == count);
        CHECK(room_count <= asked);
        REQUIRE(room_batches.size() == pointer_batches.size());
        for (std::size_t i = 0; i < pointer_batches.size(); ++i) {
            CHECK(room_batches[i].first == pointer_batches[i].first);
            CHECK(room_batches[i].count == pointer_batches[i].count);
            CHECK(room_batches[i].pipeline == pointer_batches[i].pipeline);
        }
        REQUIRE(count > 0);
        CHECK(std::memcmp(room_out.data(), plain.data(), count * sizeof(ParticleVertex)) == 0);
        for (std::size_t i = room_count; i < room_out.size(); ++i) CHECK(room_out[i].position.x == 9.0f);
        return asked;
    };
    CHECK(check_room(scene) == 30);
    scene.modern = nullptr;
    CHECK(check_room(scene) == 30);

    // Nothing to show: the room is not asked for, modern or classic.
    int calls = 0;
    auto room = [&](std::uint32_t) -> ParticleVertex* {
        ++calls;
        return out.data();
    };
    game::ParticleSystem empty;
    ParticleStreamScene none;
    none.view_proj = projection();
    none.modern = &lighting;
    std::vector<ParticleBatch> none_batches{{0, 6, -1}};
    CHECK(builder.build(none, empty, looks.call(), room, none_batches) == 0);
    CHECK(calls == 0);
    CHECK(none_batches.empty());
    game::ParticleSystem near_only;
    game::Particle near_p;
    near_p.position.z = -1; // nearer than the classic two units
    near_only.set_still(1, a, std::vector<game::Particle>{near_p});
    none.modern = nullptr;
    CHECK(builder.build(none, near_only, looks.call(), room, none_batches) == 0);
    CHECK(calls == 0);

    // No room: nothing written, no run left, modern or classic.
    auto no_room = [](std::uint32_t) -> ParticleVertex* { return nullptr; };
    std::vector<ParticleBatch> null_batches{{0, 6, -1}};
    CHECK(builder.build(none, system, looks.call(), no_room, null_batches) == 0);
    CHECK(null_batches.empty());
    scene.modern = &lighting;
    null_batches = {{0, 6, -1}};
    CHECK(builder.build(scene, system, looks.call(), no_room, null_batches) == 0);
    CHECK(null_batches.empty());
}
