// The frame's surface table the character shaders read (render/actor_surface_table.h), shared by Vulkan's
// ActorRenderer and the Direct3D 12 path's looks.
#include <doctest/doctest.h>

#include <array>

#include "assets/character.h"
#include "assets/model.h"
#include "render/actor_draw.h"
#include "render/actor_surface_table.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

// An M2 batch's tracks, stood in: `alpha` on the scene's clock, or `clip_alpha` on a clip's sequence.
struct Tracks final : assets::MaterialAnimation {
    float alpha = 1.0f, clip_alpha = 1.0f;
    void sample(std::uint64_t, glm::vec4& color, glm::mat3& uv) const override {
        color = glm::vec4(1.0f, 0.5f, 1.0f, alpha);
        uv = glm::mat3(1.0f);
        uv[2] = glm::vec3(0.5f, 0.25f, 1.0f);
    }
    bool sample_in(std::size_t, std::uint32_t, std::uint64_t, const assets::SequenceBlend*, glm::vec4& color,
                   glm::mat3& uv) const override {
        color = glm::vec4(1.0f, 1.0f, 1.0f, clip_alpha);
        uv = glm::mat3(1.0f);
        return true;
    }
};

} // namespace

TEST_CASE("Actor surface table: record 0, a mesh's parts with their looks sampled, the hidden and faded parts") {
    ActorSurfaceTable table;
    table.begin();
    REQUIRE(table.records().size() == 1);
    CHECK_FALSE(table.hidden(0));
    Tracks unseen, fading, still;
    unseen.alpha = 0.0f;
    fading.alpha = 0.3f;
    const ActorSurface rest;
    const std::array<ActorSurfaceTable::Part, 4> parts{{
        {&rest, nullptr, true},  // not animated: as it is
        {&rest, &unseen, true},  // faded out: not drawn
        {&rest, &fading, true},  // an opaque part fading: drawn blended
        {&rest, &fading, false}, // a blended one fading: as it is
    }};
    const auto at = table.add(parts.size(), [&](std::size_t k) { return parts[k]; }, 1000, nullptr);
    REQUIRE(at == 1u);
    REQUIRE(table.records().size() == 5);
    CHECK(table.records()[1].tint == rest.tint);
    CHECK(table.records()[3].tint == glm::vec4(1.0f, 0.5f, 1.0f, 0.3f));
    CHECK(table.records()[3].uv_u == glm::vec4(1.0f, 0.0f, 0.5f, 0.0f)); // u' = u + 0.5
    CHECK(table.hidden(2));
    CHECK_FALSE(table.hidden(3));
    CHECK(table.faded(3));
    CHECK_FALSE(table.faded(4));
    CHECK_FALSE(table.faded(1));
    // A second mesh's table goes after the first.
    CHECK(table.add(1, [&](std::size_t) { return ActorSurfaceTable::Part{&rest, &still, true}; }, 1000, nullptr) == 5u);
    // A new frame starts again from record 0.
    table.begin();
    CHECK(table.records().size() == 1);
    CHECK_FALSE(table.hidden(2));
}

TEST_CASE("Actor surface table: a clip that names a part draws it on the clip's sequence, the rest on the clock") {
    Tracks part, other;
    part.clip_alpha = 0.25f;
    other.clip_alpha = 0.25f;
    assets::AnimationClip clip;
    clip.source_sequence = 3;
    clip.part_looks.push_back({&part});
    ActorDraw a;
    a.clip = &clip;
    CHECK(actor_takes_clip_looks(a));
    CHECK(actor_clip_names_part(a, &part));
    CHECK_FALSE(actor_clip_names_part(a, &other));
    glm::vec4 color;
    glm::mat3 uv;
    actor_part_look(part, 1000, &a, color, uv);
    CHECK(color.a == 0.25f);
    actor_part_look(other, 1000, &a, color, uv);
    CHECK(color.a == 1.0f); // on the scene's clock
    actor_part_look(part, 1000, nullptr, color, uv);
    CHECK(color.a == 1.0f);
    // Not an M2 sequence's clip: the clock's look.
    clip.source_sequence = -1;
    actor_part_look(part, 1000, &a, color, uv);
    CHECK(color.a == 1.0f);
    a.clip = nullptr;
    CHECK_FALSE(actor_takes_clip_looks(a));
}
