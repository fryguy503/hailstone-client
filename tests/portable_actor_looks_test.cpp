// The portable actors (Direct3D 12) play an M2 batch's material animation on its vertices, as the Vulkan actor
// renderer plays it on its surface records.
#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "assets/character.h"
#include "game/world_state.h"
#include "portable_actor_fixtures.h"
#include "render/actor_draw.h"
#include "render/portable_actors.h"
#include "render/renderer.h"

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
    draw.global_ms = 1234;
    std::vector<rhi::Draw> draws;
    actors.append_models(draws, glm::mat4(1), std::span(&draw, 1), 0, false);
    REQUIRE_FALSE(draws.empty());
    const auto still = trace.vertices;
    REQUIRE_FALSE(still.empty());
    CHECK(draws.front().blend == rhi::Blend::Opaque);

    draw.mesh = &mesh;
    draws.clear();
    actors.append_models(draws, glm::mat4(1), std::span(&draw, 1), 0, false);
    CHECK(tracks->asked == 1234);
    REQUIRE_FALSE(draws.empty());
    REQUIRE(trace.vertices.size() == still.size());
    CHECK(looks_applied(still, trace.vertices) == 0);
    for (const auto& d : draws) CHECK(d.blend == rhi::Blend::Alpha); // an opaque batch fading is drawn blended

    // Faded out: not drawn at all.
    tracks->alpha = 0.0f;
    draws.clear();
    actors.append_models(draws, glm::mat4(1), std::span(&draw, 1), 0, false);
    CHECK(draws.empty());
    CHECK(actors.instances() == 1);
}

