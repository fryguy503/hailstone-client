#include <doctest/doctest.h>

#include <string>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/model.h"
#include "game/view_distance.h"
#include "render/object_build.h"
#include "render/object_plan.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

assets::Material material(std::string name, assets::BlendMode blend, std::vector<std::string> frames) {
    assets::Material m;
    m.name = std::move(name);
    m.blend = blend;
    m.frames = std::move(frames);
    return m;
}

// Three parts, out of pass order: blended glass, an opaque wall, an additive flame of two frames.
assets::Mesh test_mesh() {
    assets::Mesh mesh;
    for (int i = 0; i < 3; ++i) mesh.vertices.push_back({glm::vec3(static_cast<float>(i), 0, 0)});
    mesh.indices = {0, 1, 2, 0, 2, 1, 1, 2, 0};
    mesh.materials = {material("glass", assets::BlendMode::Transparent50, {"glass.bmp"}),
                      material("wall", assets::BlendMode::Opaque, {"wall.bmp"}),
                      material("fire1", assets::BlendMode::Additive, {"fire1.bmp", "fire2.bmp"}),
                      material("gone", assets::BlendMode::Invisible, {"gone.bmp"})};
    mesh.materials[2].frame_delay_ms = 200;
    mesh.parts = {{0, 3, 0}, {3, 3, 1}, {6, 3, 2}, {0, 3, 3}};
    return mesh;
}

ObjectModel model(bool casts, bool blends, std::uint64_t cover = 0) {
    ObjectModel m;
    m.parts.emplace_back();
    m.casts = casts;
    m.blends = blends;
    m.cover_id = cover;
    m.bounds = {glm::vec3(0.0f), 1.0f};
    return m;
}

ObjectInstance at(int handle, float x, std::uint64_t key = 0,
                  ObjectPlacementPreview preview = ObjectPlacementPreview::None) {
    ObjectInstance i;
    i.model = handle;
    i.transform = glm::translate(glm::mat4(1.0f), glm::vec3(x, 0, 0));
    i.motion_key = key;
    i.placement_preview = preview;
    return i;
}

// Looking down +x from the origin, reversed depth (near 1, far 0) as the Vulkan renderer's.
glm::mat4 view_proj(bool reversed) {
    const glm::mat4 view = glm::lookAt(glm::vec3(0, 0, 0), glm::vec3(1, 0, 0), glm::vec3(0, 0, 1));
    const glm::mat4 conventional = glm::perspective(1.0f, 1.0f, 0.5f, 1000.0f) * view;
    // z' = w - z: reversed depth.
    return reversed ? glm::mat4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0, 0, 0, 1, 1) * conventional : conventional;
}

} // namespace

TEST_CASE("Object build: a model's parts by pass, their texture slots and what they cast") {
    const auto m = test_mesh();
    ObjectTextureSlots slots;
    std::vector<ObjectTextureSource> sources;
    list_object_texture_sources(m, slots, sources);
    // Every drawn frame once, with a texture pack's maps for each material's first frame; the invisible one none.
    CHECK(sources.size() == 4);
    CHECK(slots.contains("wall.bmp#o"));
    CHECK(slots.contains("wall.bmp#n"));
    CHECK_FALSE(slots.contains("gone.bmp#o"));
    for (const auto& [key, slot] : slots) CHECK(slot == 0); // reserved
    // A second model with the same textures needs none of them.
    std::vector<ObjectTextureSource> again;
    list_object_texture_sources(m, slots, again);
    CHECK(again.empty());

    slots.at("wall.bmp#o") = 5;
    slots.at("fire2.bmp") = 7;
    forget_unfilled_object_textures(sources, slots);
    CHECK(slots.size() == 2); // the filled keys stay

    const auto parts = build_object_parts(m, [&](const std::string& key) {
        const auto it = slots.find(key);
        return it == slots.end() ? 0u : it->second;
    });
    REQUIRE(parts.size() == 3);
    CHECK(parts[0].pass == ObjectPass::Opaque);
    CHECK(parts[0].texture == 5);
    CHECK(parts[1].pass == ObjectPass::Blended);
    CHECK(parts[1].opacity == doctest::Approx(0.5f));
    CHECK(parts[2].pass == ObjectPass::Additive);
    CHECK(parts[2].flame);
    CHECK(parts[2].frames == std::vector<std::uint32_t>{0, 7});
    CHECK(object_frame_texture(parts[2], 0) == 0);
    CHECK(object_frame_texture(parts[2], 250) == 7);

    ObjectModel built;
    set_object_parts(built, parts);
    CHECK(built.casts);
    CHECK(built.blends);
    CHECK(built.cover_id != 0);
    ObjectModel second;
    set_object_parts(second, parts);
    CHECK(second.cover_id != built.cover_id);

    const auto geometry = build_object_geometry(m);
    CHECK(geometry.vertices.size() == 3);
    CHECK(geometry.bounds.radius > 0.0f);
    CHECK(geometry.flames.size() == 1);
}

TEST_CASE("Object plan: the frame's instances, their matrices and their motion") {
    std::vector<ObjectModel> models{model(true, false), model(false, false)};
    models[1].parts.clear(); // not loaded yet
    const auto model_for = [&](int h) -> const ObjectModel* {
        const auto i = static_cast<std::size_t>(h);
        return i < models.size() && models[i].drawable() ? &models[i] : nullptr;
    };
    std::vector<glm::mat4> now(4), before(4);
    ObjectMotion motion;
    ObjectFramePlan plan;
    const std::vector<ObjectInstance> frame1{at(0, 10, 3), at(1, 20), at(0, 30)};
    motion.begin(1);
    plan_object_instances(frame1, model_for, nullptr, 4, &motion, now, before, plan);
    REQUIRE(plan.prepared.size() == 2);
    CHECK(plan.stats.prepared == 2);
    CHECK(plan.prepared[1].instance == 1);
    CHECK(now[1][3].x == doctest::Approx(30.0f));
    CHECK(before[0][3].x == doctest::Approx(10.0f)); // nothing kept yet: where it is
    CHECK(plan.prepared[0].bounds.center.x == doctest::Approx(10.0f));

    // The next frame: the keyed door moved; its matrix a frame ago is the last one.
    const std::vector<ObjectInstance> frame2{at(0, 12, 3)};
    motion.begin(2);
    plan_object_instances(frame2, model_for, nullptr, 4, &motion, now, before, plan);
    CHECK(now[0][3].x == doctest::Approx(12.0f));
    CHECK(before[0][3].x == doctest::Approx(10.0f));
    // The same frame again keeps the frame before.
    motion.begin(2);
    plan_object_instances(frame2, model_for, nullptr, 4, &motion, now, before, plan);
    CHECK(before[0][3].x == doctest::Approx(10.0f));
}

TEST_CASE("Object plan: past the limit, the previewed and visible instances first, input order kept") {
    std::vector<ObjectModel> models{model(true, false), model(false, false)};
    const auto model_for = [&](int h) -> const ObjectModel* { return &models[static_cast<std::size_t>(h)]; };
    const glm::mat4 vp = view_proj(true);
    std::vector<glm::mat4> now(3), before(3);
    ObjectFramePlan plan;
    // Behind the camera: a caster, then one that casts nothing; in view: two, then a preview.
    const std::vector<ObjectInstance> instances{at(0, -50), at(1, -60), at(1, 50), at(1, 60),
                                                at(1, 70, 0, ObjectPlacementPreview::Allowed)};
    plan_object_instances(instances, model_for, &vp, 3, nullptr, now, before, plan);
    REQUIRE(plan.prepared.size() == 3);
    CHECK(plan.stats.dropped == 2);
    CHECK(plan.stats.dropped_visible == 0);
    CHECK(plan.dropped(0));
    CHECK(plan.dropped(1));
    CHECK_FALSE(plan.dropped(4));
    CHECK(plan.prepared[0].bounds.center.x == doctest::Approx(50.0f));
    CHECK(plan.prepared[2].placement_preview == ObjectPlacementPreview::Allowed);
}

TEST_CASE("Object plan: the blended instances back to front in either depth convention") {
    std::vector<ObjectModel> models{model(true, true), model(true, false)};
    const auto model_for = [&](int h) -> const ObjectModel* { return &models[static_cast<std::size_t>(h)]; };
    std::vector<glm::mat4> now(8), before(8);
    ObjectFramePlan plan;
    const std::vector<ObjectInstance> instances{at(0, 20), at(0, 80), at(1, 40), at(0, -30), at(0, 50)};
    plan_object_instances(instances, model_for, nullptr, 8, nullptr, now, before, plan);
    for (const bool reversed : {true, false}) {
        CAPTURE(reversed);
        std::vector<ObjectVisible> visible, blended;
        plan_object_visible(plan.prepared, view_proj(reversed), ObjectPhase::All, reversed, visible, blended);
        CHECK(visible.size() == 4); // not the one behind
        REQUIRE(blended.size() == 3);
        CHECK(blended[0].prepared->bounds.center.x == doctest::Approx(80.0f));
        CHECK(blended[1].prepared->bounds.center.x == doctest::Approx(50.0f));
        CHECK(blended[2].prepared->bounds.center.x == doctest::Approx(20.0f));
        plan_object_visible(plan.prepared, view_proj(reversed), ObjectPhase::Opaque, reversed, visible, blended);
        CHECK(blended.empty());
    }
}

TEST_CASE("Object plan: push blocks, shadow casters and the cover signature") {
    ObjectModel m = model(true, false, 9);
    ObjectPart part;
    part.texture = 3;
    part.surface.normal = 2;
    part.surface.flags = 16;
    part.lit = false;
    part.fog = false;
    part.alpha_ref = 0.25f;
    m.parts = {part};
    ObjectPrepared p{&m, 4, {glm::vec3(0.0f), 1.0f}, glm::mat4(1.0f), ObjectPlacementPreview::Blocked, 0};
    game::ViewDistance view;
    ObjectPush pc = object_scene_push(glm::mat4(1.0f), glm::vec3(1, 2, 3), view, 0.75f);
    CHECK(pc.camera_pos.w == doctest::Approx(0.75f));
    object_part_push(pc, part, p, view, false, 0.75f, 0);
    CHECK(pc.texture == (3u | (2u << 16)));
    CHECK(pc.instance == 4);
    CHECK(pc.flags == (16u | object_flags::kUnlit | object_flags::kNoFog | (2u << object_flags::kPreviewShift)));
    CHECK(pc.fog.x == kNoFogStart);
    CHECK(pc.fog.z == doctest::Approx(0.25f));
    CHECK(object_part_drawn(part, 0, false));
    part.flame = true;
    CHECK_FALSE(object_part_drawn(part, 0, true));

    SceneLighting lighting{};
    lighting.shadow_view_proj[0] = glm::ortho(-10.0f, 10.0f, -10.0f, 10.0f, -10.0f, 10.0f);
    const ObjectPush layer = object_layer_push(lighting, 0, nullptr, 0.0f);
    std::vector<ObjectPrepared> prepared{p, p, p};
    prepared[1].placement_preview = ObjectPlacementPreview::None;
    prepared[2].placement_preview = ObjectPlacementPreview::None;
    prepared[2].bounds.center = glm::vec3(100, 0, 0); // out of the cascade
    std::vector<const ObjectPrepared*> casters;
    plan_object_layer_casters(prepared, lighting, 0, layer, casters);
    REQUIRE(casters.size() == 1); // a preview casts nothing
    CHECK(casters[0] == &prepared[1]);
    plan_object_layer_casters(prepared, lighting, kWaterLayer, layer, casters);
    CHECK(casters.empty());

    lighting.cover = glm::vec4(-10.0f, -10.0f, 1.0f / 20.0f, 10.0f); // a 20-unit square, 20 deep
    lighting.cover_params = glm::vec4(1.0f / 20.0f, 1.0f, 0.0f, 0.0f);
    const auto signature = object_cover_signature(prepared, lighting);
    CHECK(signature != 0);
    prepared[1].transform = glm::translate(glm::mat4(1.0f), glm::vec3(0.5f, 0, 0));
    CHECK(object_cover_signature(prepared, lighting) != signature);
}

TEST_CASE("Object plan: a sun cascade's signature follows its casters, where they stand and their cut-outs' frames") {
    ObjectModel m = model(true, false);
    ObjectPart cutout;
    cutout.texture = 3;
    cutout.frames = {3, 4};
    cutout.frame_delay_ms = 100;
    cutout.alpha_ref = 0.5f;
    m.parts = {cutout};
    ObjectModel other = model(true, false);
    const ObjectPrepared p{&m, 0, {glm::vec3(0.0f), 1.0f}, glm::mat4(1.0f), ObjectPlacementPreview::None, 0};
    std::vector<ObjectPrepared> prepared{p, p};
    prepared[1].transform = glm::translate(glm::mat4(1.0f), glm::vec3(2, 0, 0));
    prepared[1].bounds.center = glm::vec3(2, 0, 0);
    const Frustum view = frustum_from(glm::ortho(-10.0f, 10.0f, -10.0f, 10.0f, -10.0f, 10.0f));
    const auto signature = object_shadow_signature(prepared, view, 0);
    CHECK(signature != 0);
    CHECK(object_shadow_signature(prepared, view, 50) == signature); // the same frame of the cut-out
    CHECK(object_shadow_signature(prepared, view, 150) != signature); // its next frame
    // The sum of each instance's hash: in any order, the same.
    CHECK(signature == object_shadow_hash(m, prepared[0].transform, 0) + object_shadow_hash(m, prepared[1].transform, 0));
    std::swap(prepared[0], prepared[1]);
    CHECK(object_shadow_signature(prepared, view, 0) == signature);
    // Moved, another model, a preview or out of view: another number.
    auto moved = prepared;
    moved[0].transform = glm::translate(glm::mat4(1.0f), glm::vec3(2.5f, 0, 0));
    CHECK(object_shadow_signature(moved, view, 0) != signature);
    auto swapped = prepared;
    swapped[0].model = &other;
    CHECK(object_shadow_signature(swapped, view, 0) != signature);
    auto previewed = prepared;
    previewed[0].placement_preview = ObjectPlacementPreview::Allowed;
    CHECK(object_shadow_signature(previewed, view, 0) == object_shadow_hash(m, prepared[1].transform, 0));
    auto away = prepared;
    away[0].bounds.center = glm::vec3(100, 0, 0);
    CHECK(object_shadow_signature(away, view, 0) == object_shadow_hash(m, prepared[1].transform, 0));
    std::vector<ObjectPrepared> none;
    CHECK(object_shadow_signature(none, view, 0) == 0);
}
