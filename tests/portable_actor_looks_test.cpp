// The portable actors (Direct3D 12) play an M2 batch's material animation in the frame's surface table, as the Vulkan
// actor renderer plays it.
#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <regex>
#include <span>
#include <string>
#include <vector>

#include "assets/character.h"
#include "game/world_state.h"
#include "portable_actor_fixtures.h"
#include "render/actor_constants.h"
#include "render/actor_draw.h"
#include "render/actor_lamps.h"
#include "render/actor_surface.h"
#include "render/portable_actors.h"
#include "render/renderer.h"
#include "render/scene_lighting.h"

using namespace hailstone;
using namespace hailstone::render;
using namespace hailstone::test::portable_actor_fixtures;

namespace {
// An M2 batch's tracks, stood in: its texture moves (0.5, 0.25) and its texels take `alpha`, on the scene's clock.
struct Tracks final : assets::MaterialAnimation {
    float alpha = 0.5f;
    mutable std::uint64_t asked = 0;
    void sample(std::uint64_t time_ms, glm::vec4& color, glm::mat3& uv) const override {
        asked = time_ms;
        color = glm::vec4(1.0f, 0.5f, 1.0f, alpha);
        uv = glm::mat3(1.0f);
        uv[2] = glm::vec3(0.5f, 0.25f, 1.0f);
    }
};

// How many of `now`'s vertices are not `still`'s moved by (0.5, 0.25) with their green and alpha halved (Tracks).
std::size_t looks_applied(const std::vector<rhi::Vertex>& still, const std::vector<rhi::Vertex>& now) {
    std::size_t wrong = 0;
    for (std::size_t i = 0; i < still.size(); ++i) {
        const auto& a = still[i];
        const auto& b = now[i];
        const bool ok = std::abs(b.u - (a.u + 0.5f)) < 1e-5f && std::abs(b.v - (a.v + 0.25f)) < 1e-5f && b.r == a.r &&
                        std::abs(b.g - std::lround(a.g * 0.5f)) <= 1 && std::abs(b.a - std::lround(a.a * 0.5f)) <= 1;
        wrong += ok ? 0 : 1;
    }
    return wrong;
}
} // namespace

TEST_CASE("Portable actors play an M2 batch's colour, transparency and texture motion") {
    Trace trace;
    auto renderer = trace.renderer();
    auto world = std::make_unique<game::WorldState>();
    human(*world, 1);
    PortableActors actors(renderer, library());
    const auto model = actors.inspect(world->spawns.at(1)).model;
    REQUIRE(model);
    const auto plain = model->default_mesh();
    auto mesh = plain;
    auto tracks = std::make_shared<Tracks>();
    REQUIRE_FALSE(mesh.materials.empty());
    for (auto& m : mesh.materials) m.animation = tracks;
    ActorDraw draw;
    draw.model = model.get();
    draw.mesh = &plain;
    draw.clip = &model->first_clip({"P01", "O01"});
    actors.append_models(glm::mat4(1), glm::vec3(0), std::span(&draw, 1), 1.234);
    REQUIRE(present(renderer, finish(actors)));
    REQUIRE(trace.opaque.count > 0);
    CHECK(trace.translucent.count == 0);
    // No surface: the plain material, record 0 alone after the lighting.
    CHECK(trace.lighting.size() == sizeof(SceneLighting) + sizeof(ActorSurface));

    // The same parts animated: each its record in the frame's surface table, sampled on the scene's clock as Vulkan's
    // ActorRenderer samples it (render/actor_surface_table.h), which actor.frag reads.
    draw.mesh = &mesh;
    actors.append_models(glm::mat4(1), glm::vec3(0), std::span(&draw, 1), 1.234);
    REQUIRE(present(renderer, finish(actors)));
    CHECK(tracks->asked == 1234);
    REQUIRE(trace.lighting.size() > sizeof(SceneLighting) + sizeof(ActorSurface));
    ActorSurface record{};
    std::memcpy(&record, trace.lighting.data() + sizeof(SceneLighting) + sizeof(ActorSurface), sizeof(record));
    CHECK(record.tint.a == doctest::Approx(0.5f));
    CHECK(record.tint.g == doctest::Approx(0.5f));
    CHECK(record.uv_u.z == doctest::Approx(0.5f));
    CHECK(record.uv_v.z == doctest::Approx(0.25f));
    // An opaque batch fading is drawn blended, with its record.
    CHECK(trace.opaque.count == 0);
    REQUIRE(trace.translucent.count > 0);
    for (std::uint32_t i = 0; i < trace.translucent.count; ++i) {
        const auto& part = trace.parts[trace.translucent.first + i];
        CHECK(part.pass == 1);
        ActorPush push{};
        std::memcpy(&push, part.push, sizeof(push));
        CHECK((static_cast<std::uint32_t>(push.material.z) & 4095u) != 0);
    }

    // Faded out: not drawn at all.
    tracks->alpha = 0.0f;
    actors.append_models(glm::mat4(1), glm::vec3(0), std::span(&draw, 1), 1.234);
    CHECK_FALSE(finish(actors));
    CHECK(actors.instances() == 1);
}

TEST_CASE("Portable actors skinned on the CPU play an M2 batch's looks on their vertices") {
    Trace trace;
    auto renderer = trace.renderer(false); // a module without rhi::Actors
    auto world = std::make_unique<game::WorldState>();
    human(*world, 1);
    PortableActors actors(renderer, library());
    const auto model = actors.inspect(world->spawns.at(1)).model;
    REQUIRE(model);
    const auto plain = model->default_mesh();
    auto mesh = plain;
    auto tracks = std::make_shared<Tracks>();
    for (auto& m : mesh.materials) m.animation = tracks;
    ActorDraw draw;
    draw.model = model.get();
    draw.mesh = &plain;
    draw.clip = &model->first_clip({"P01", "O01"});
    draw.global_ms = 1234;
    std::vector<rhi::Draw> draws;
    actors.append_models(glm::mat4(1), glm::vec3(0), std::span(&draw, 1), 0);
    actors.draws(draws, false);
    REQUIRE_FALSE(draws.empty());
    const auto still = trace.vertices;
    REQUIRE_FALSE(still.empty());
    CHECK(draws.front().blend == rhi::Blend::Opaque);

    draw.mesh = &mesh;
    draws.clear();
    actors.append_models(glm::mat4(1), glm::vec3(0), std::span(&draw, 1), 0);
    actors.draws(draws, false);
    CHECK(tracks->asked == 1234);
    REQUIRE_FALSE(draws.empty());
    REQUIRE(trace.vertices.size() == still.size());
    CHECK(looks_applied(still, trace.vertices) == 0);
    for (const auto& d : draws) CHECK(d.blend == rhi::Blend::Alpha); // an opaque batch fading is drawn blended

    tracks->alpha = 0.0f;
    draws.clear();
    actors.append_models(glm::mat4(1), glm::vec3(0), std::span(&draw, 1), 0);
    actors.draws(draws, false);
    CHECK(draws.empty());
}

TEST_CASE("OpenGL actors: the module's own sizes are those of the blocks it is handed") {
    // The module does not link GLM, so it spells the sizes out: a field added to one of these structs moves them.
    std::ifstream in(HAILSTONE_SOURCE_DIR "/src/render/opengl/actor_passes.inc", std::ios::binary);
    REQUIRE(in);
    const std::string code{std::istreambuf_iterator<char>(in), {}};
    const auto constant = [&](const std::string& name) {
        std::smatch m;
        const std::regex line("constexpr std::(?:size_t|uint32_t) " + name + R"( = (\d+)(?: \* (\d+))?;)");
        REQUIRE_MESSAGE(std::regex_search(code, m, line), name);
        return std::stoull(m[1].str()) * (m[2].matched ? std::stoull(m[2].str()) : 1ull);
    };
    CHECK(constant("kActorSceneLightingBytes") == sizeof(SceneLighting));
    CHECK(constant("kActorSurfaceBytes") == sizeof(ActorSurface));
    CHECK(constant("kActorLampRecordBytes") == sizeof(ActorLampRecord));
    CHECK(constant("kActorLampSlots") == kActorLampSlots);
}
