#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>

#include "game/view_distance.h"
#include "render/actor_lamps.h"
#include "render/actor_model.h"
#include "render/camera_fade.h"
#include "render/head_look.h"
#include "render/lamp_shadow_plan.h"
#include "render/portable_effects.h"
#include "render/rhi.h"

namespace hailstone::assets { struct AnimationClip; struct SequenceBlend; struct PointLight; }
namespace hailstone::core::frame_sections { class Lap; }

namespace hailstone::render {

class Renderer;
struct ActorDraw;
struct SceneLighting;

// What the frame's characters are drawn with (PortableActors::finish), as Vulkan's ActorRenderer has it.
struct ActorScene {
    const SceneLighting* lighting = nullptr; // the frame's lighting, modern or classic; null: none drawn
    game::ViewDistance view;                 // the fog
    // Indices into the frame's draws: the opaque parts before draws[opaque_at], the blended and additive ones before
    // draws[translucent_at] (rhi::Actors).
    std::uint32_t opaque_at = 0, translucent_at = 0;
    // After PortableEffects::compose: the sun's cascades and the reflection (none in the classic scene).
    std::span<const PortableEffects::ShadowView> cascades;
    std::optional<PortableEffects::MirrorView> mirror;
    ActorLampLight lamps = ActorLampLight::Fast; // display.actor_lamps
    int dye_boost = 0;                           // display.dye_boost, percent
    bool materials = false;                      // the modern materials (SceneOptions::quality.materials)
    // The zone lights' shadows (render/lamp_shadow_plan.h): each zone light's shadow entry this frame, and the lights
    // that have one (Character Lamp Light leaves them to each pixel, with their shadows). Empty: none has one.
    std::span<const std::int32_t> lamp_shadows;
    std::span<const std::uint32_t> lamp_shadowed;
    // The lamps' live cubes this frame: the characters in each light's reach drawn into them (rhi::Actors::lamp_faces).
    std::span<const LampLive> lamp_live;
};

// One per zone. The renderer must outlive the actors. Models, appearances and texture
// pixels are prepared on a worker. Only the renderer thread creates and releases handles. The characters are skinned on
// the GPU and drawn by the module with the Vulkan renderer's actor shaders (rhi::Actors): each mesh goes up once, and
// each frame its bones (render/actor_palette.h) and its parts (render/actor_parts.h). A module without rhi::Actors
// (rhi::kDrawsActors: Metal's) is given them as draws instead, skinned on the CPU (draws).
class PortableActors {
public:
    PortableActors(Renderer& renderer, std::shared_ptr<const assets::CharacterLibrary> library);
    ~PortableActors();
    PortableActors(const PortableActors&) = delete;
    PortableActors& operator=(const PortableActors&) = delete;

    // The client's viewer-specific visibility set. Only read during append.
    void set_hidden_spawns(const std::unordered_set<std::uint32_t>* ids);
    void set_actor_clip(float distance);
    // The camera's view matrix, before append: an M2's billboards (a held item's own bones, a creature's live bones)
    // turn to it, as with render::ActorRenderer::set_camera_view. Unset, they keep their model's facing.
    void set_camera_view(const glm::mat4& view);
    void set_player_motion(const PlayerMotion& motion);
    // Hailstone's head tracking (render/head_look.h), as render::ActorRenderer::set_head_look.
    void set_head_look(const HeadLookTargets& targets);
    void set_camera_fade(CameraFadeView fade);
    std::optional<bool> jump_animation_playing(std::uint32_t id) const;
    // Behind the loading screen (`behind`): looks are put up within render::kLoadingLookBuildBudgetMs a frame, and
    // some of the frame's workers dress beside the queue's own thread, as with render::ActorRenderer (the GPU path's
    // looks, render/actor_looks.h).
    void set_dressing_behind_loading_screen(bool behind);

    void poll_models(const std::shared_ptr<const game::HeightTables>& tables);
    std::optional<ActorModelQueue::Choice> request_model(const game::Spawn& spawn,
                                                        core::JobPriority urgency = core::JobPriority::Normal);
    // Immediate lookup for synchronous viewer setup, preview changes and mount linking.
    ActorModelQueue::Choice inspect(const game::Spawn& spawn);
    // The M2 debug commands' overrides, as render::ActorRenderer's of the same names: a model drawn for one spawn in
    // place of its own (null puts its own back), and every spawn holding IT<from> drawn holding IT<to> (0 puts it
    // back); both until the zone changes.
    void set_spawn_model(std::uint32_t spawn_id, std::shared_ptr<const assets::CharacterModel> model);
    void set_item_swap(std::uint32_t from, std::uint32_t to);
    void clear_item_swaps();
    std::shared_ptr<const assets::CharacterModel> model_for(const game::Spawn& spawn) { return inspect(spawn).model; }

    // These include off-camera actors within the actor clip, so collision doesn't depend on camera orientation.
    const assets::CharacterModel* drawn_model(std::uint32_t id) const;
    // /debug_animinfo, as render::ActorRenderer::describe_animation: describe_pose of the spawn as last drawn.
    std::vector<std::string> describe_animation(std::uint32_t id) const;
    // /debug_animtrace, as render::ActorRenderer::trace_animation: one line of the spawn as last drawn, empty when it
    // was not.
    std::string trace_animation(std::uint32_t id) const;
    // As render::ActorRenderer::drawn_look: the head's turn the spawn was drawn with last.
    HeadLook drawn_look(std::uint32_t id) const;
    bool drawn_transform(std::uint32_t id, glm::mat4& world) const;
    bool drawn_bone(std::uint32_t id, int bone, glm::mat4& world) const;
    // What the actors' effects (app/actor_emitters.h, app/actor_glows.h) read, as render::ActorRenderer's of the same
    // names: the dressed mesh (its emitters and glows), whether it stands, whether it plays clip `code` and how far
    // in, and its whole body's clip with its time, loop, scale and the M2 sequence it blends out of.
    const assets::CharacterMesh* drawn_mesh(std::uint32_t id) const;
    // How opaque it was drawn (ActorRenderer::drawn_alpha: its fade), 0 to 1; 0 when it was not.
    float drawn_alpha(std::uint32_t id) const;
    // As render::ActorRenderer's: where the name hangs (the model's name bone), and a rider's head on its mount's
    // seat (false when it is not seated this frame).
    bool drawn_name_position(std::uint32_t id, glm::vec3& position) const;
    bool drawn_rider_top(std::uint32_t id, glm::vec3& top) const;
    bool drawn_standing(std::uint32_t id) const;
    bool drawn_playing(std::uint32_t id, std::string_view code, float& time) const;
    bool drawn_clip(std::uint32_t id, const assets::AnimationClip*& clip, float& time, bool& loop, float& scale,
                    std::optional<assets::SequenceBlend>& from) const;
    bool spawn_bounds(std::uint32_t id, glm::vec3& center, float& radius) const;
    bool spawn_pose(std::uint32_t id, SpawnPose& out) const;
    bool spawn_local_triangles(std::uint32_t id, std::vector<glm::vec3>& out) const;

    // The shadow clip (ActorRenderer::set_shadow_reach): only characters within `reach` of `from` cast, and with the
    // sun's shadows drawn (`sun`) those out of view within it are posed too. Unset: none out of view.
    void set_shadow_reach(const glm::vec3& from, float reach, bool sun);
    // After append: whether a character posed this frame within the shadow clip stands in `view` (a kept sun
    // cascade's), as ActorRenderer::casts_in.
    bool casts_in(const Frustum& view) const;
    // The lamps whose caches are drawn (PointShadows::caster_reach), before append: a character out of view within one
    // of them, and the shadow clip, is posed too (actor_needs_pose), to cast into its live cube.
    void set_lamp_reach(const PointShadowReach& reach);
    // After append: whether a character posed this frame within the shadow clip stands in the reach of the light at
    // `light` (`radius`), not hidden behind `occluder` (point_shadow_hidden), as ActorRenderer::any_in_reach
    // (render/lamp_shadow_plan.h's movers).
    bool in_lamp_reach(const glm::vec3& light, float radius, std::span<const float> occluder = {}) const;
    // The zone's lights (assets::Zone::lights), each frame: the characters' lamps' grid (render/light_grid.h), built
    // again when they change.
    void set_zone_lights(std::span<const assets::PointLight> lights);

    // Absolute scene time: animates and poses the frame's characters. `lap`, when given, is marked as Vulkan's
    // ActorRenderer steps are (client_app_vulkan.cpp): "actors animate_spawns" after the animation, "actors
    // prepare_spawns" after the posing; the caller marks the rest.
    void append(const glm::mat4& view_proj, const glm::vec3& eye, const game::WorldState& world,
                std::uint32_t hidden_id, double seconds, core::frame_sections::Lap* lap = nullptr);
    // Model tools only. Resolve explicit immutable meshes and materials synchronously.
    void append_models(const glm::mat4& view_proj, const glm::vec3& eye, std::span<const ActorDraw> models,
                       double seconds);
    // After append, for a module that does not draw rhi::Actors (Renderer::draws_actors false: the OpenGL one): the
    // characters as draws, skinned here on the CPU, appended to `draws`; their frame buffer is released by the next
    // append, so submit them first. Nothing for a module that draws rhi::Actors.
    void draws(std::vector<rhi::Draw>& draws, bool modern);
    // The CPU path's opaque draws moved to the blended pass by the camera, at their original opacity.
    std::span<const rhi::Draw> faded_casters() const;
    // After append: the frame's characters for the module, valid (with everything it points to) until the next append;
    // null when none are drawn, or the module draws them as draws (above).
    const rhi::Actors* finish(const ActorScene& scene);
    bool ready() const; // All requested looks settled, including absent models.
    std::size_t instances() const; // Visible actors emitted by the last append.
    void wait_idle(); // Loading tools and tests only. The next append collects completed work.

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace hailstone::render
