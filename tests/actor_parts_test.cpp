// The characters' meshes and constants both renderers share (render/actor_parts.h, render/actor_lamps.h,
// render/light_grid.h): Vulkan's ActorRenderer and the Direct3D 12 path's PortableActors put the same bytes up.
#include <doctest/doctest.h>

#include <array>
#include <cstring>
#include <memory>
#include <vector>

#include "assets/character.h"
#include "render/actor_lamps.h"
#include "render/actor_parts.h"
#include "render/actor_surface.h"
#include "render/light_grid.h"
#include "render/material_state.h"
#include "render/point_shadows.h"
#include "render/scene_lighting.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

// A triangle of three parts: plain, a Luclin piece with a tint layer and an armour flag, additive; then an invisible
// one, which is not drawn.
assets::CharacterMesh mesh() {
    assets::CharacterMesh m;
    m.vertices.resize(3);
    m.vertices[1].position = {1, 2, 3};
    m.vertices[1].uv = {0.25f, 0.5f};
    m.vertices[1].bones = {4, 5, 0, 0};
    m.vertices[1].weights = {0.75f, 0.25f, 0, 0};
    m.vertices[2].uv2 = {0.125f, 1};
    m.indices = {0, 1, 2, 0, 1, 2, 0, 1, 2, 0, 1, 2};
    for (std::uint32_t i = 0; i < 4; ++i) m.parts.push_back({3 * i, 3, i});
    m.materials.resize(4);
    m.materials[0].frames = {"plain.bmp"};
    m.materials[1].frames = {"robe.bmp"};
    m.materials[1].tint_layer = "robe_layer.bmp";
    m.materials[1].armor = true;
    m.materials[1].two_sided = true;
    m.materials[2].frames = {"glow.bmp", "glow2.bmp"};
    m.materials[2].frame_delay_ms = 100;
    m.materials[2].blend = assets::BlendMode::Additive;
    m.materials[3].frames = {"none.bmp"};
    m.materials[3].blend = assets::BlendMode::Invisible;
    m.tints = {0, 0xff102030u, 0};
    return m;
}

} // namespace

TEST_CASE("Actor parts: the vertices as actor.vert reads them") {
    const auto m = mesh();
    const auto bytes = actor_vertex_bytes(m);
    REQUIRE(bytes.size() == 3 * sizeof(ActorVertex));
    ActorVertex v{};
    std::memcpy(&v, bytes.data() + sizeof(ActorVertex), sizeof(v));
    CHECK(v.position == glm::vec3(1, 2, 3));
    CHECK(v.uv == glm::vec2(0.25f, 0.5f));
    CHECK(v.bones == std::array<std::uint16_t, 4>{4, 5, 0, 0});
    CHECK(v.weights == glm::vec4(0.75f, 0.25f, 0, 0));
    CHECK(v.tangent == 0u); // none
    std::memcpy(&v, bytes.data() + 2 * sizeof(ActorVertex), sizeof(v));
    CHECK(v.uv2 == glm::vec2(0.125f, 1));
}

TEST_CASE("Actor parts: each drawn part's textures, look and pass, then its slots") {
    const auto m = mesh();
    const auto plans = plan_actor_parts(m);
    REQUIRE(plans.size() == 3); // the invisible part is not drawn
    CHECK(plans[0].part.pass == ActorPass::Opaque);
    CHECK(plans[1].part.pass == ActorPass::Opaque);
    CHECK(plans[2].part.pass == ActorPass::Additive);
    CHECK(plans[1].part.first_index == 3);
    CHECK(plans[1].part.tint == 0xff102030u);
    CHECK(plans[1].part.armor);
    CHECK(plans[1].part.two_sided);
    REQUIRE(plans[1].texture2);
    CHECK(plans[1].texture2->name == "robe_layer.bmp");
    CHECK_FALSE(plans[0].texture2);
    REQUIRE(plans[2].frames.size() == 2);
    CHECK(plans[2].part.frame_delay_ms == 100);
    // The pack's maps of its first frame, read as data.
    CHECK(plans[0].normal.map == assets::TextureMap::Normal);
    CHECK(plans[0].rough.map == assets::TextureMap::Roughness);
    CHECK(plans[0].normal.key() != plans[0].frames[0].key());
    CHECK(plans[0].normal.key() != plans[0].rough.key());

    // Slots by name: the robe's layer has one, the pack's maps none.
    const auto slot = [](const ActorTextureRef& ref) -> std::uint32_t {
        if (ref.map) return 0;
        if (ref.name == "plain.bmp") return 1;
        if (ref.name == "robe.bmp") return 2;
        if (ref.name == "robe_layer.bmp") return 3;
        if (ref.name == "glow.bmp") return 4;
        if (ref.name == "glow2.bmp") return 5;
        return 0;
    };
    const auto plain = resolve_actor_part(plans[0], slot);
    CHECK(plain.texture == 1);
    CHECK(plain.texture2 == 0xffffffffu); // none
    CHECK(plain.normal_map == 0);
    const auto robe = resolve_actor_part(plans[1], slot);
    CHECK(robe.texture == 2);
    CHECK(robe.texture2 == 3);
    const auto glow = resolve_actor_part(plans[2], slot);
    CHECK(glow.frames == std::vector<std::uint32_t>{4, 5});

    std::vector<ActorPart> parts{plain, robe, glow};
    const auto offsets = actor_pass_offsets(parts);
    CHECK(offsets == std::array<std::size_t, 4>{0, 2, 2, 3});
    const auto shadows = actor_shadow_draws(parts);
    // The two opaque untextured-in-shadow parts join (their alpha tests read nothing), the additive one casts none.
    REQUIRE(shadows.size() == 1);
    CHECK(shadows[0].first_index == 0);
    CHECK(shadows[0].index_count == 6);
}

TEST_CASE("Actor parts: the push blocks the colour, shadow and mirror passes draw a part with") {
    ActorPart part;
    part.frames = {4, 5};
    part.texture = 4;
    part.frame_delay_ms = 100;
    part.rough_map = 7;
    part.normal_map = 9;
    part.tint = 0xff101010u;
    part.armor = true;
    part.alpha_ref = 0.5f;
    part.opacity = 0.5f;
    part.fog = false;
    const auto push = actor_part_push(part, 12, 3, 0.5f, 150, 100);
    CHECK(push.texture == (5u | 7u << 16)); // the second frame at 150 ms, the roughness map above
    CHECK(push.texture2 == (0xffffu | 9u << 16)); // no second layer, the normal map above
    CHECK(push.tint == boosted_dye(0xff101010u, 100));
    CHECK(push.bone_offset == 12);
    CHECK(push.material.x == 0.5f);
    CHECK(push.material.y == 0.25f);
    CHECK(push.material.z == actor_surface_token(3, true, false));
    CHECK(push.material.w == actor_part_flags(false, true));
    part.pass = ActorPass::Additive;
    CHECK(actor_part_push(part, 12, 3, 0.5f, 150, 100).material.w == push.material.w);
    const auto dim = actor_part_push(part, 12, 3, 0.5f, 150, 100, 0.5f);
    CHECK(dim.material.y == 0.125f);
    CHECK(dim.material.w == push.material.w + 128 * 4);
    part.armor = false;
    CHECK(actor_part_push(part, 12, 0, 1.0f, 0, 100).tint == 0xff101010u); // Dye Boost is for armour alone

    const auto shadow = actor_shadow_push(part, 12, 3, 150);
    CHECK(shadow.texture == 5u); // no maps
    CHECK(shadow.bone_offset == 12);
    CHECK(shadow.tint == 0u);
    CHECK(shadow.texture2 == 0u);
    CHECK(shadow.material == glm::vec4(0.5f, 1.0f, 3.0f, 0.0f));
}

TEST_CASE("Actor parts: who is posed, in view or for a shadow within the shadow clip") {
    const Frustum view = frustum_from(glm::mat4(1.0f));
    bool visible = true;
    CHECK(actor_needs_pose(&view, glm::vec3(0), 0.5f, false, glm::vec3(0), 0, {}, &visible));
    CHECK(visible);
    CHECK_FALSE(actor_needs_pose(&view, glm::vec3(10, 0, 0), 0.5f, false, glm::vec3(0), 0, {}, &visible));
    CHECK_FALSE(visible);
    CHECK(actor_needs_pose(&view, glm::vec3(10, 0, 0), 0.5f, true, glm::vec3(0), 20, {}, &visible));
    CHECK_FALSE(actor_needs_pose(&view, glm::vec3(10, 0, 0), 0.5f, true, glm::vec3(0), 5, {}, &visible));
    CHECK(actor_needs_pose(nullptr, glm::vec3(10, 0, 0), 0.5f, false, glm::vec3(0), 0));
}

TEST_CASE("Light grid: the zone's lights as light_grid.glsl reads them, and at least one cell and number") {
    std::vector<assets::PointLight> lights(2);
    lights[0].position = {10, 20, 30};
    lights[0].radius = 50;
    lights[0].color = {1, 0.5f, 0.25f};
    lights[1].position = {300, 20, 30};
    lights[1].radius = 40;
    const std::vector<float> keys{0.0f, 7.0f};
    auto grid = build_light_grid(lights);
    const auto bytes = light_grid_lights(grid, lights, keys);
    REQUIRE(bytes.size() == 32 + 2 * sizeof(GpuPointLight));
    glm::vec4 header{};
    glm::uvec4 dims{};
    std::memcpy(&header, bytes.data(), 16);
    std::memcpy(&dims, bytes.data() + 16, 16);
    CHECK(glm::vec2(header) == grid.origin);
    CHECK(header.z == doctest::Approx(1.0f / grid.cell));
    CHECK(dims == glm::uvec4(grid.width, grid.height, 2, 0));
    GpuPointLight second{};
    std::memcpy(&second, bytes.data() + 32 + sizeof(GpuPointLight), sizeof(second));
    CHECK(second.position_radius == glm::vec4(300, 20, 30, 40));
    CHECK(second.color.w == 7.0f); // its shadow key

    LightGrid empty;
    pad_light_grid(empty);
    CHECK(empty.cells.size() == 1);
    CHECK(empty.indices.size() == 1);
    CHECK(light_grid_lights(empty, {}, {}).size() == 32);
}

TEST_CASE("Character lamps: the lamp constants without zone_lamps.comp, and the records for the drawn") {
    std::vector<assets::PointLight> lights(1);
    lights[0].position = {0, 0, 0};
    lights[0].radius = 30;
    lights[0].color = {0.5f, 0.5f, 0.5f};
    SceneLighting lighting{};
    lighting.params.x = 1.0f;
    lighting.vision.w = 0.8f;
    lighting.lights[2].color = glm::vec4(1, 0, 0, 0);
    const auto constants = actor_lamp_constants(lights, lighting);
    REQUIRE(constants.size() == kMaxSceneLights + 2);
    CHECK(glm::vec3(constants[2]) == actor_lamp_linear(glm::vec3(1, 0, 0), 1.0f));
    // zone.frag's (zone_lamps.comp `zone`): its colour as baked_to_linear gives it, and a grey lamp holds steady.
    CHECK(glm::vec3(constants[kMaxSceneLights]) * 2.5f == actor_lamp_linear(glm::vec3(0.5f), 1.0f));
    CHECK(constants[kMaxSceneLights].w == 1.0f);
    // A warm one wavers by up to 12 %, by its number and the clock.
    for (const float t : {0.0f, 1.3f, 7.7f}) {
        const float f = lamp_flicker(3, glm::vec3(1.0f, 0.5f, 0.2f), t);
        CHECK(f >= 0.88f);
        CHECK(f <= 1.0f);
    }
    CHECK(glm::vec3(constants[kMaxSceneLights + 1]) == actor_lamp_linear(glm::vec3(0.5f), 0.8f));
    CHECK(constants[kMaxSceneLights + 1].w == 900.0f);
    CHECK(actor_lamp_constants({}, lighting).size() == kMaxSceneLights + 2);

    CHECK(actor_lamp_records_apply(ActorLampLight::Fast, true, lighting));
    CHECK_FALSE(actor_lamp_records_apply(ActorLampLight::Exact, true, lighting));
    CHECK_FALSE(actor_lamp_records_apply(ActorLampLight::Fast, false, lighting));
    lighting.params.x = 0.0f;
    CHECK_FALSE(actor_lamp_records_apply(ActorLampLight::Fast, true, lighting));
    lighting.params.x = 1.0f;

    // Two characters: one far from the lamp (a record), one whose radius makes no sense (none).
    auto grid = build_light_grid(lights);
    ActorLampSum sum;
    const auto scene = actor_lamp_scene(grid, lights, sum.linear_colors(lights, lighting.vision.w), {}, lighting);
    std::vector<std::uint32_t> table(kActorLampSlots, 12345u);
    std::vector<std::byte> records(sizeof(ActorLampRecord) * 4);
    ActorLampRecord scratch{};
    ActorLampCounts counts;
    const auto used = write_actor_lamp_records(sum, scene, table.data(), records.data(), scratch, counts,
                                               [](auto&& visit) {
                                                   visit(glm::vec3(5, 0, 0), 1.0f, 3u);
                                                   visit(glm::vec3(5, 0, 0), -1.0f, 9u);
                                               });
    CHECK(used == 1);
    CHECK(table[3] == 0u);
    CHECK(table[9] == kNoActorLampRecord);
    CHECK(table[4] == 12345u); // an offset nobody drew from is left alone
    ActorLampRecord record{};
    std::memcpy(&record, records.data(), sizeof(record));
    CHECK(record.header.x == 3u);
}
