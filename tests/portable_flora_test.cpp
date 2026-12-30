// The flora for the renderer module (Direct3D 12): the same plants as Vulkan's FloraRenderer chooses, handed over as
// rhi::Flora for flora.vert / flora.frag and lawn.vert / lawn.frag.
#include <doctest/doctest.h>

#include <cstring>
#include <memory>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "assets/zone.h"
#include "portable_actor_fixtures.h"
#include "render/flora_selection.h"
#include "render/portable_flora.h"
#include "render/renderer.h"
#include "render/scene_lighting.h"

using namespace hailstone;
using namespace hailstone::render;
using namespace hailstone::test::portable_actor_fixtures;

namespace {

// An EQG zone's own flora: one definition (its picture missing, so the white slot), three plants in one tile, the
// third out of reach.
std::unique_ptr<assets::Zone> meadow() {
    auto zone = std::make_unique<assets::Zone>();
    auto& flora = zone->flora;
    auto& def = flora.definitions.emplace_back();
    def.texture = "missing.dds";
    def.cross = true;
    def.sway = true;
    def.sway_displacement = 0.1f;
    def.sway_period = 2.0f;
    for (float x : {2.0f, 6.0f, 5000.0f}) {
        auto& p = flora.instances.emplace_back();
        p.position = {x, 0.0f, 0.0f};
        p.width = 2.0f;
        p.height = 3.0f;
        p.rotation = 90.0f;
    }
    flora.tile_size = 8192.0f;
    flora.tiles.push_back({glm::vec2(-4096.0f), 0, 3});
    return zone;
}

// Looking along +x from behind the plants.
glm::mat4 view_proj(const glm::vec3& eye) {
    return glm::perspective(glm::radians(60.0f), 1.0f, 0.5f, 2000.0f) *
           glm::lookAt(eye, eye + glm::vec3(1, 0, 0), glm::vec3(0, 0, 1));
}

} // namespace

TEST_CASE("Portable flora: the Vulkan renderer's plants, lighting, frame and draws for the module") {
    Trace trace;
    auto renderer = trace.renderer();
    const auto zone = meadow();
    PortableFlora flora(renderer, *zone);
    SceneLighting lighting;
    lighting.ambient = glm::vec4(0.2f, 0.2f, 0.2f, 0.0f);
    lighting.directional = glm::vec4(0.4f, 0.4f, 0.4f, 0.0f);
    lighting.camera = glm::vec4(1, 2, 3, 1);
    const glm::vec3 eye(-10, 0, 2);
    flora.set_pushers(std::array{glm::vec4(2, 0, 0, 4)});
    flora.set_draw_at(7);
    const auto* f = flora.build(view_proj(eye), eye, 12.5, lighting, false, false);
    REQUIRE(f);
    CHECK(flora.instances() == 2); // the third is past the reach
    CHECK(f->draw_at == 7);
    REQUIRE(f->draw_count == 1);
    CHECK(f->draws[0].lawn == 0);
    CHECK(f->draws[0].vertices == 12); // two crossed quads (flora.vert)
    CHECK(f->draws[0].indexed == 0);
    CHECK(f->corners == lawn_tuft_corners().data()); // for the lawn's
    CHECK(f->corner_count == lawn_tuft_corners().size());
    CHECK(f->draws[0].first == 0);
    CHECK(f->draws[0].count == 2);
    REQUIRE(f->plant_count == 2);
    const auto* plants = static_cast<const FloraPlant*>(f->plants);
    CHECK(glm::vec3(plants[0].position_turn) == glm::vec3(2, 0, 0));
    CHECK(plants[0].position_turn.w == doctest::Approx(glm::radians(90.0f)));
    CHECK(plants[0].size.z == doctest::Approx(0.1f)); // the sway's reach and period
    CHECK(plants[0].size.w == doctest::Approx(2.0f));
    CHECK((plants[0].flags & 0xffu) == 0);       // the white slot: its picture is missing
    CHECK((plants[0].flags >> 8 & 7u) == 4u);   // the whole picture
    CHECK((plants[0].flags & 0x800u) != 0);     // crossed
    // The lighting block is the frame's, as the shaders read it, and the frame buffer the classic light and pushers.
    REQUIRE(f->lighting_bytes == sizeof(SceneLighting));
    CHECK(static_cast<const SceneLighting*>(f->lighting)->camera == lighting.camera);
    REQUIRE(f->frame_bytes == sizeof(FloraFrame));
    const auto* frame = static_cast<const FloraFrame*>(f->frame);
    CHECK(frame->classic.w == 0.0f); // classic
    CHECK(frame->classic.r > 0.0f);
    CHECK(frame->params.x == 1.0f); // one pusher
    CHECK(frame->pushers[0] == glm::vec4(2, 0, 0, 4));
    CHECK(f->coverage == 0);
    // The push block: the view, the clock and the lawn's curve as the Vulkan renderer gives them.
    FloraPush push;
    std::memcpy(&push, f->push, sizeof(push));
    CHECK(push.view_proj == view_proj(eye));
    CHECK(push.time.x == doctest::Approx(12.5f));
    CHECK(push.curve == glm::vec4(kLawnFull, kLawnNear, kLawnMid, LawnLook{}.lean));
    CHECK(push.counts.w == LawnLook{}.face);
    CHECK(f->texture_count == 1);
    CHECK(f->textures[0].id != 0);

    // Slope Lean and Face Camera at 0: the blades upright, turned as they grew.
    flora.set_lawn_look({.lean = 0.0f, .face = 0.0f});
    f = flora.build(view_proj(eye), eye, 12.5, lighting, false, false);
    REQUIRE(f);
    std::memcpy(&push, f->push, sizeof(push));
    CHECK(push.curve.w == 0.0f);
    CHECK(push.counts.w == 0.0f);
    flora.set_lawn_look({});

    // Modern, with the materials: the module's samples for the cutout's coverage.
    f = flora.build(view_proj(eye), eye, 13.0, lighting, true, true);
    REQUIRE(f);
    CHECK(static_cast<const FloraFrame*>(f->frame)->classic.w == 1.0f);
    CHECK(f->coverage == 1);

    // Hidden grass skipped, and its counts only while they are asked for.
    CHECK(f->hide_covered == 0);
    CHECK(f->counts == nullptr);
    flora.set_hide_covered(true);
    f = flora.build(view_proj(eye), eye, 13.0, lighting, true, true);
    REQUIRE(f);
    CHECK(f->hide_covered == 1);
    CHECK(f->counts == nullptr);
    flora.set_counting(true);
    f = flora.build(view_proj(eye), eye, 13.0, lighting, true, true);
    REQUIRE(f);
    CHECK(f->counts != nullptr);
    CHECK(flora.stats().plants == 2);
    CHECK_FALSE(flora.stats().tested);

    // None in reach: nothing for the module.
    const glm::vec3 far(-20000, 0, 2);
    CHECK_FALSE(flora.build(view_proj(far), far, 14.0, lighting, true, false));
    CHECK(flora.instances() == 0);
}

TEST_CASE("Portable flora: a zone without flora hands the module none and uploads nothing") {
    Trace trace;
    auto renderer = trace.renderer();
    assets::Zone zone;
    {
        PortableFlora flora(renderer, zone);
        CHECK_FALSE(flora.build(glm::mat4(1), glm::vec3(0), 0.0, SceneLighting{}, true, true));
        CHECK(trace.textures == 0);
    }
    const auto green = meadow();
    {
        PortableFlora flora(renderer, *green);
        CHECK(trace.textures == 1); // the white slot
    }
    CHECK(trace.textures == 0);
}
