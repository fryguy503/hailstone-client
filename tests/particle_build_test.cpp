#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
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

struct ModernScene {
    SceneLighting lighting;
    ParticleStreamScene scene;
    ModernScene() {
        lighting.params.w = 0.125f;
        scene.view_proj = projection();
        scene.modern = &lighting;
        scene.glow = kParticleGlow;
    }
};

game::Particle screen_particle(float rank, float z = -4.0f, float width = 2.0f, float height = 2.0f,
                               float size_factor = 1.0f) {
    game::Particle p;
    p.position.z = z;
    p.width = width;
    p.height = height;
    p.size_factor = size_factor;
    p.rank = rank;
    return p;
}

std::vector<game::Particle> centered_ranks(std::size_t n, float z = -4.0f, float width = 2.0f, float height = 2.0f,
                                           float size_factor = 1.0f) {
    std::vector<game::Particle> out;
    out.reserve(n);
    for (std::size_t i = 0; i < n; ++i)
        out.push_back(screen_particle((static_cast<float>(i) + 0.5f) / static_cast<float>(n), z, width, height,
                                      size_factor));
    return out;
}

struct SpellFixture {
    game::ParticleSystem system;
    std::size_t definition = 0;
    SpellFixture() {
        assets::EmitterDefinition d;
        d.texture = "spark.tga";
        definition = system.add_definition(d);
    }
    void add(game::EmitterKey key, std::vector<game::Particle> particles) {
        system.set_still(key, definition, std::move(particles));
    }
};

struct Built {
    std::uint32_t count = 0;
    std::vector<ParticleVertex> vertices;
    std::vector<ParticleBatch> batches;
};

Built build_stream(ParticleStreamBuilder& builder, const ParticleStreamScene& scene,
                   const game::ParticleSystem& system, Looks& looks) {
    Built out;
    out.vertices.resize(ParticleStreamBuilder::kMaxVertices);
    out.count = builder.build(scene, system, looks.call(), out.vertices.data(), out.batches);
    return out;
}

bool same_vertices(const Built& a, const Built& b) {
    return a.count == b.count &&
           std::memcmp(a.vertices.data(), b.vertices.data(), a.count * sizeof(ParticleVertex)) == 0;
}

float quad_alpha(const Built& built, std::size_t quad) { return built.vertices[quad * 6].color.a; }

std::size_t faded_quads(const Built& built) {
    std::size_t faded = 0;
    for (std::size_t q = 0; q < built.count / 6; ++q)
        if (quad_alpha(built, q) < 1.0f) ++faded;
    return faded;
}

float alpha_sum(const Built& built) {
    float sum = 0.0f;
    for (std::size_t q = 0; q < built.count / 6; ++q) sum += quad_alpha(built, q);
    return sum;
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

TEST_CASE("Spell fill: a full-screen particle and the modern stream budget") {
    const glm::mat4 vp = projection();
    const glm::vec3 right(1.0f, 0.0f, 0.0f), up(0.0f, 1.0f, 0.0f), eye(0.0f);
    const auto full = screen_particle(0.0f);
    CHECK(particle_screen_share(full, 0, 0.0f, right, up, eye, vp) == doctest::Approx(1.0f));
    auto hidden = full;
    hidden.hidden = true;
    CHECK(particle_screen_share(hidden, 0, 0.0f, right, up, eye, vp) == doctest::Approx(0.0f));

    ModernScene modern;
    Looks looks({3});

    // 150 particles: at the trigger, nothing is cut.
    {
        SpellFixture fixture;
        fixture.add(game::EmitterKey::spell(5, 7), centered_ranks(150));
        ParticleStreamBuilder builder;
        const Built off = build_stream(builder, modern.scene, fixture.system, looks);
        auto scene = modern.scene;
        scene.spell_fill = SpellFill{true, 999, 0.0};
        const Built on = build_stream(builder, scene, fixture.system, looks);
        CHECK(on.count == 150u * 6u);
        CHECK(same_vertices(off, on));
    }
    // 151: every quad shows, and the three highest ranks fade a little.
    {
        SpellFixture fixture;
        fixture.add(game::EmitterKey::spell(5, 7), centered_ranks(151));
        ParticleStreamBuilder builder;
        auto scene = modern.scene;
        scene.spell_fill = SpellFill{true, 999, 0.0};
        const Built on = build_stream(builder, scene, fixture.system, looks);
        REQUIRE(on.count == 151u * 6u);
        std::vector<float> faded;
        for (std::size_t q = 0; q < 151; ++q)
            if (quad_alpha(on, q) < 1.0f) faded.push_back(quad_alpha(on, q));
        REQUIRE(faded.size() == 3);
        const float keep = spell_fill_limit(151.0f) / 151.0f;
        std::array<float, 3> expected{};
        for (std::size_t k = 0; k < 3; ++k) {
            const float rank = (148.5f + static_cast<float>(k)) / 151.0f;
            expected[k] = spell_keep_alpha(rank, keep);
        }
        std::sort(faded.begin(), faded.end());
        std::sort(expected.begin(), expected.end());
        for (std::size_t k = 0; k < 3; ++k) CHECK(faded[k] == doctest::Approx(expected[k]));
    }
    // 300: the 46 lowest ranks, 12 of them faded, their alphas adding up to 40 screens.
    {
        SpellFixture fixture;
        fixture.add(game::EmitterKey::spell(5, 7), centered_ranks(300));
        ParticleStreamBuilder builder;
        auto scene = modern.scene;
        scene.spell_fill = SpellFill{true, 999, 0.0};
        const Built on = build_stream(builder, scene, fixture.system, looks);
        REQUIRE(on.count == 46u * 6u);
        CHECK(faded_quads(on) == 12);
        CHECK(std::abs(alpha_sum(on) - 40.0f) <= 0.01f);
    }
    // 300, the player's own: whole, the same bytes as off.
    {
        SpellFixture fixture;
        fixture.add(game::EmitterKey::spell(5, 7), centered_ranks(300));
        ParticleStreamBuilder builder;
        const Built off = build_stream(builder, modern.scene, fixture.system, looks);
        auto scene = modern.scene;
        scene.spell_fill = SpellFill{true, 5, 0.0};
        const Built on = build_stream(builder, scene, fixture.system, looks);
        CHECK(same_vertices(off, on));
    }
    // 300 own and 20 of another caster (ranks i / 20): own whole, 12 of the other's.
    {
        SpellFixture fixture;
        fixture.add(game::EmitterKey::spell(5, 7), centered_ranks(300, -4.0f));
        std::vector<game::Particle> other;
        other.reserve(20);
        for (int i = 0; i < 20; ++i)
            other.push_back(screen_particle(static_cast<float>(i) / 20.0f, -5.0f));
        fixture.add(game::EmitterKey::spell(9, 7), std::move(other));
        ParticleStreamBuilder builder;
        auto scene = modern.scene;
        scene.spell_fill = SpellFill{true, 5, 0.0};
        const Built on = build_stream(builder, scene, fixture.system, looks);
        REQUIRE(on.count == (300u + 12u) * 6u);
        std::size_t other_faded = 0;
        for (std::size_t q = 0; q < 12; ++q) {
            CHECK(on.vertices[q * 6].position.z == doctest::Approx(-5.0f));
            if (quad_alpha(on, q) < 1.0f) ++other_faded;
        }
        CHECK(other_faded == 3);
        for (std::size_t q = 12; q < 312; ++q) {
            CHECK(on.vertices[q * 6].position.z == doctest::Approx(-4.0f));
            CHECK(quad_alpha(on, q) == doctest::Approx(1.0f));
        }
    }
    // 300 with a local key: neither counted nor cut, the same bytes as off.
    {
        SpellFixture fixture;
        fixture.add(game::EmitterKey(3), centered_ranks(300));
        ParticleStreamBuilder builder;
        const Built off = build_stream(builder, modern.scene, fixture.system, looks);
        auto scene = modern.scene;
        scene.spell_fill = SpellFill{true, 999, 0.0};
        const Built on = build_stream(builder, scene, fixture.system, looks);
        CHECK(same_vertices(off, on));
    }
    // Limited then off, one builder: off is as before.
    {
        SpellFixture fixture;
        fixture.add(game::EmitterKey::spell(5, 7), centered_ranks(300));
        ParticleStreamBuilder builder;
        const Built off = build_stream(builder, modern.scene, fixture.system, looks);
        auto scene = modern.scene;
        scene.spell_fill = SpellFill{true, 999, 0.0};
        const Built on = build_stream(builder, scene, fixture.system, looks);
        CHECK_FALSE(same_vertices(off, on));
        const Built off_again = build_stream(builder, modern.scene, fixture.system, looks);
        CHECK(same_vertices(off, off_again));
    }
    // 300 built twice, at seconds 0 and 1: the same bytes.
    {
        SpellFixture fixture;
        fixture.add(game::EmitterKey::spell(5, 7), centered_ranks(300));
        ParticleStreamBuilder builder;
        auto scene = modern.scene;
        scene.spell_fill = SpellFill{true, 999, 0.0};
        const Built first = build_stream(builder, scene, fixture.system, looks);
        scene.spell_fill.seconds = 1.0;
        const Built second = build_stream(builder, scene, fixture.system, looks);
        CHECK(same_vertices(first, second));
    }
}

TEST_CASE("Spell fill: the cut comes before the 20,000 quad limit") {
    ModernScene modern;
    Looks looks({3});
    SpellFixture fixture;
    fixture.add(game::EmitterKey::spell(1, 7), centered_ranks(21000, -4.0f));
    std::vector<game::Particle> small;
    small.reserve(200);
    for (int i = 0; i < 200; ++i)
        small.push_back(screen_particle((static_cast<float>(i) + 0.5f) / 200.0f, -8.0f, 2.0f, 2.0f, 0.02f));
    fixture.add(game::EmitterKey::spell(2, 7), std::move(small));
    ParticleStreamBuilder builder;
    const Built off = build_stream(builder, modern.scene, fixture.system, looks);
    REQUIRE(off.count == 20000u * 6u);
    for (std::size_t q = 0; q < 20000; ++q)
        CHECK(off.vertices[q * 6].position.z == doctest::Approx(-4.0f));
    auto scene = modern.scene;
    scene.spell_fill = SpellFill{true, 999, 0.0};
    const Built on = build_stream(builder, scene, fixture.system, looks);
    REQUIRE(on.count == 246u * 6u);
    std::size_t small_quads = 0;
    for (std::size_t q = 0; q < 246; ++q) {
        const float z = on.vertices[q * 6].position.z;
        if (z == doctest::Approx(-8.0f)) ++small_quads;
        else CHECK(z == doctest::Approx(-4.0f));
    }
    CHECK(small_quads == 200);
}

TEST_CASE("Spell fill: classic quads are cut and faded by the same budget") {
    ParticleStreamScene scene;
    scene.view_proj = projection();
    scene.glow = 1.0f;
    Looks looks({3});
    {
        SpellFixture fixture;
        fixture.add(game::EmitterKey::spell(5, 7), centered_ranks(300));
        ParticleStreamBuilder builder;
        auto limited = scene;
        limited.spell_fill = SpellFill{true, 999, 0.0};
        const Built on = build_stream(builder, limited, fixture.system, looks);
        REQUIRE(on.count == 46u * 6u);
        CHECK(faded_quads(on) == 12);
        CHECK(std::abs(alpha_sum(on) - 40.0f) <= 0.01f);
    }
    {
        SpellFixture fixture;
        fixture.add(game::EmitterKey::spell(5, 7), centered_ranks(150));
        ParticleStreamBuilder builder;
        const Built off = build_stream(builder, scene, fixture.system, looks);
        auto limited = scene;
        limited.spell_fill = SpellFill{true, 999, 0.0};
        const Built on = build_stream(builder, limited, fixture.system, looks);
        CHECK(same_vertices(off, on));
    }
}
