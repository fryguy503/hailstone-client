#pragma once

// Animated character models (classic WLD skeletal actors), skinned on the GPU:
// each vertex follows one bone, and every instance's bone matrices (with its
// position, heading and scale folded in) go to a per-frame storage buffer.
// Textures use one bindless array, as in the zone renderer.

#include <algorithm>
#include <array>
#include <utility>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <future>
#include <mutex>
#include <optional>
#include <map>
#include <random>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "assets/character.h"
#include "assets/character_hands.h"
#include "core/latest_jobs.h"
#include "game/spawn_animation.h"
#include "game/world_state.h"
#include "render/actor_constants.h"
#include "render/actor_dress_queue.h"
#include "render/actor_lamps.h"
#include "render/actor_layers.h"
#include "render/actor_surface.h"
#include "render/bone_history.h"
#include "render/culling.h"
#include "render/gpu.h"
#include "render/point_shadows.h"
#include "render/scene_lighting.h"
#include "render/texture_claims.h"
#include "render/vk_context.h"

namespace hailstone::game {
struct ViewDistance;
}

namespace hailstone::render {

// One model to draw.
struct ActorDraw {
    const assets::CharacterModel* model = nullptr;
    // Geometry to draw (an appearance from CharacterLibrary::dress), or
    // nullptr for the model's default geometry.
    const assets::CharacterMesh* mesh = nullptr;
    glm::vec3 position{0.0f}; // model origin, world coordinates
    float yaw = 0.0f;         // radians, counterclockwise from +X (the model's front)
    float scale = 1.0f;
    // Current clip and time; when blend < 1, the pose is mixed from
    // previous_clip at previous_time (weight 1 - blend).
    const assets::AnimationClip* clip = nullptr;
    float time = 0.0f;
    bool loop = true;
    bool holding = false; // game::holds_item: the clips are the model's holding variants (CharacterModel::clip)
    assets::PackState pack; // what an animation pack's rules read (style, combat): CharacterModel::clip
    std::shared_ptr<const assets::PackChooser> pack_plays; // keeps pack.chooser alive while the draw is kept
    const assets::AnimationClip* previous_clip = nullptr;
    float previous_time = 0.0f;
    bool previous_loop = true; // the previous clip's loop flag: a played-out one-shot holds its last frame
    float blend = 1.0f;
    // The upper body's own animation (render/actor_layers.h: an action over the legs): when `upper_clip` is set,
    // the bones `bone_groups` puts in game::kUpperBones are posed from it (blended the same way), the others from
    // `clip`. Unset: the whole body plays `clip`.
    const assets::AnimationClip* upper_clip = nullptr;
    float upper_time = 0.0f;
    bool upper_loop = true;
    const assets::AnimationClip* upper_previous_clip = nullptr;
    float upper_previous_time = 0.0f;
    bool upper_previous_loop = true;
    float upper_blend = 1.0f;
    const std::vector<std::uint8_t>* bone_groups = nullptr; // per bone of the model (game/anim_layers.h)
    // A rider hangs from its mount's dag 0xe (PlayerClient_AttachRiderToMount, the actor vtable +0x1b8): its
    // model's world matrix is the bone's world matrix (`parent`, the mount's scale included; ActorRenderer::seat_rider);
    // its own scale, position and yaw are unused.
    bool attached = false;
    glm::mat4 parent{1.0f};
    float alpha = 1.0f; // actor visibility supplied by its owner, independent of material opacity
    // An M2 creature's live bones (assets::LiveBone): the scene's clock its global sequences keep, and the camera's
    // view (the world to the eye) its billboards face; unset, they are not turned.
    std::uint32_t global_ms = 0;
    std::optional<glm::mat4> camera_view;
    // Who this is from frame to frame (a spawn's id + 1), for its motion under the temporal upscaler: its bones a frame
    // ago are drawn beside this frame's (ActorRenderer::prepare). 0: none kept, it moves with the camera only.
    std::uint64_t motion_key = 0;
};

// A race/gender is resolved once per renderer. No spawn or renderer references cross to the worker.
class ActorModelQueue {
public:
    struct Choice {
        std::shared_ptr<const assets::CharacterModel> model;
        bool actor = false;
        bool human_fallback = false;
    };
    struct Stats {
        std::size_t resolved = 0, synchronous = 0, pending = 0;
        double worker_ms = 0.0, synchronous_ms = 0.0;
    };
    static core::JobPriority priority(const game::WorldState& world, std::uint32_t id, bool hidden,
                                      float distance, float clip);
    // nullopt means not ready. A completed lookup (even a missing model) always has a Choice.
    std::optional<Choice> lookup(const std::shared_ptr<const assets::CharacterLibrary>& library,
                                 const std::shared_ptr<const game::HeightTables>& tables,
                                 std::uint16_t race, std::uint8_t gender, bool defer,
                                 core::JobPriority urgency = core::JobPriority::Normal);
    void poll();
    Stats stats() const;
    void stop();
    void wait_idle() { if (jobs_) jobs_->wait_idle(); } // tests

private:
    struct Result {
        Choice choice;
        double ms = 0.0;
    };
    Stats stats_;
    std::unordered_map<std::uint32_t, Choice> choices_;
    std::unique_ptr<core::LatestJobs<std::uint32_t, Result>> jobs_;
};

struct ActorRenderStats {
    ActorModelQueue::Stats model_lookups;
    std::size_t instances = 0;
    std::size_t unposed = 0;  // instances in neither the view nor a shadow's reach: not posed (actor_needs_pose)
    std::size_t draws = 0;
    // Spawns given a surface table of their own this frame (a clip changing their parts' alpha: an M2 creature's)
    std::size_t own_surface_tables = 0;
    std::size_t models = 0;   // meshes (models and appearances) uploaded so far
    std::size_t dressed = 0;  // appearances applied this frame
    std::size_t undressed = 0; // in-range spawns still waiting for their model or appearance
    double dress_ms = 0.0;    // main-thread time installing distinct appearances for the GPU
    double upload_ms = 0.0;   // the frame's one upload submission of new meshes and textures (its fence wait)
    std::size_t textures = 0;
    std::size_t missing_textures = 0; // textures that failed to load (drawn untextured)
    double cpu_ms = 0.0;      // last frame's CPU time in draw()
    // Character Lamp Light, Fast (render/actor_lamps.h): this frame's records' counts and their CPU time (in
    // upload_lighting); zero with it off.
    ActorLampCounts lamps;
    double lamp_ms = 0.0;
};

// Which of the actors' passes (opaque and alpha-tested, blended, additive) a draw_prepared call records. The scene
// splits them round the grass: Opaque before it, Translucent (the blended and additive parts, which write no depth)
// after it, so the grass does not cover a glass shield or a glow. All records the three at once.
enum class ActorPhase : std::uint8_t { All, Opaque, Translucent };
// The passes [first, end) `phase` records.
struct ActorPassRange { int first = 0, end = 3; };
ActorPassRange actor_phase_passes(ActorPhase phase);

// Pose for the camera (null: always) or a shadow within the shadow clip. Without the sun, an offscreen
// actor needs a GPU pose only for a light whose active sphere it reaches. Attachments pose on demand.
bool actor_needs_pose(const Frustum* view, const glm::vec3& center, float radius, bool sun,
                      const glm::vec3& shadow_from, float shadow_reach, const PointShadowReach& points = {},
                      bool* visible = nullptr);

class ActorRenderer {
public:
    // What a zone's renderer leaves the next zone's (release_kept): the meshes on the GPU, with their textures, that
    // came from the libraries' shared cache (assets::SharedCharacterCache) and were drawn in that zone. Frees them
    // when it is not handed on.
    struct Kept;
    // `kept`: the last zone's (release_kept). What of it the new library would not hand out the same (a mesh it does
    // not share, a texture its zone archives may change) is freed; the rest is drawn as it was.
    // `scene` false: drawn into targets of the caller's own with the colour alone (the item previews), not the
    // scene's (VkContext::scene_rendering).
    ActorRenderer(VkContext& vk, std::shared_ptr<const assets::CharacterLibrary> library,
                  const std::filesystem::path& shader_dir, std::unique_ptr<Kept> kept = nullptr, bool scene = true);
    ~ActorRenderer();
    ActorRenderer(const ActorRenderer&) = delete;
    ActorRenderer& operator=(const ActorRenderer&) = delete;

    // The actor BuildActorForSpawn makes for a spawn's race and gender. Live racedata may supply a missing
    // model or race. Otherwise both a race without a row and a missing actor use HUM / HUF (human_fallback).
    // Only the latter can change race in WorldState::make_actors. `model` is null if the actor's build failed
    // (a static actor without a mesh), or when not even HUM / HUF is loaded (draw a box instead). A skeletal actor
    // with no mesh of its own (race 127's IVM) is a model with empty geometry: its held items still dress onto its
    // bones, and a bare one draws nothing.
    using ModelChoice = ActorModelQueue::Choice;
    // Immediate for a caller that needs an answer now (mount linking, animation lengths, previews).
    ModelChoice choose_model(const game::Spawn& spawn) { return *lookup_model(spawn, false); }
    // Ordinary world updates, draws and picking retry on a later frame while the model is built.
    void poll_models(const std::shared_ptr<const game::HeightTables>& tables);
    std::optional<ModelChoice> request_model(const game::Spawn& spawn,
                                             core::JobPriority urgency = core::JobPriority::Normal) {
        return lookup_model(spawn, true, urgency);
    }
    std::shared_ptr<const assets::CharacterModel> ready_model(const game::Spawn& spawn) {
        auto choice = request_model(spawn);
        return choice ? choice->model : nullptr;
    }
    // A model drawn for one spawn in place of what choose_model would give (/debug_m2_creature_change), until the zone
    // changes; null puts the spawn's own back.
    void set_spawn_model(std::uint32_t spawn_id, std::shared_ptr<const assets::CharacterModel> model);
    // Every spawn holding item model IT<from> (primary or secondary) drawn holding IT<to> instead
    // (/debug_m2_item_change: a look tried in game, assets::try_extra_item_look), until the zone changes; `to` 0 puts
    // IT<from> back, and clear_item_swaps puts every one back.
    void set_item_swap(std::uint32_t from, std::uint32_t to);
    void clear_item_swaps() { item_swaps_.clear(); }
    const std::unordered_map<std::uint32_t, std::uint32_t>& item_swaps() const { return item_swaps_; }
    // `look` with its held items swapped (set_item_swap).
    static void swap_held_items(game::Appearance& look, const std::unordered_map<std::uint32_t, std::uint32_t>& swaps);
    std::shared_ptr<const assets::CharacterModel> model_for(const game::Spawn& spawn) { return choose_model(spawn).model; }
    // The model origin's height above the spawn's z at the actor scale `scale` (SetHeights' +0x31c, a spawn's
    // heights.model_scale): 0 for WLD models, the ROOT_BONE drop for EQG ones (game/spawn_heights.h).
    static float model_z_offset(const assets::CharacterModel& model, float scale, const game::HeightTables* tables);
    // New appearances are built on a worker thread (dressing, reading their textures and building their mips: 10 to
    // 30 ms each in a busy zone); the main thread applies the finished ones in prepare_spawns, putting their meshes
    // and textures up for the GPU. The time a frame may spend applying them, in milliseconds; the rest wait for the
    // next frame (drawn as they were). The first one of a frame is always applied. 4 ms: a quarter of a 60 Hz frame.
    static constexpr double kBuildBudgetMs = 4.0;
    void set_build_budget_ms(double ms) { build_budget_ms_ = ms; }
    // The camera's actor clip distance (game::actor_clip_distance): spawns farther from the camera are not drawn,
    // and draw_spawns / draw_prepared still count them as the actor renderer's. 0 (the default): no clip.
    void set_actor_clip(float distance) { actor_clip_ = distance; }
    // Spawns the game hides (PlayerZoneClient::IsInvisible: the bazaar's Hide Traders, the barter hall's Hide
    // Buyers): not drawn, and not handed to the placeholder boxes either. Null: none.
    void set_hidden_spawns(const std::unordered_set<std::uint32_t>* ids) { hidden_ = ids; }

    // Draws every spawn that has a model, animated from its movement
    // (display_position change: idle, walk or run). Returns the ids it handled
    // (drawn, empty or past the actor clip), so the caller can draw the others
    // as boxes. hide_id: a spawn not to draw.
    const std::unordered_set<std::uint32_t>& draw_spawns(const FrameInfo& frame, const glm::mat4& view_proj,
                                                         const glm::vec3& camera_pos, const game::ViewDistance& view,
                                                         const game::WorldState& world, std::uint32_t hide_id,
                                                         float dt);
    // draw_spawns in two halves, so the shadow cascades can be drawn between them: prepare_spawns animates and
    // poses (before VkContext::begin_scene), draw_prepared records the scene pass and returns the ids drawn.
    // Set defer_lighting when the lights depend on these poses, then call upload_lighting before drawing.
    struct SpawnPreview {
        std::uint32_t id;
        glm::vec3 position;
        float heading;
    };
    // Age the animation clock without visiting the spawns or touching GPU resources on a skipped update.
    void skip_spawn_frame(float dt);
    void prepare_spawns(const FrameInfo& frame, const glm::vec3& camera_pos, const game::WorldState& world,
                        std::uint32_t hide_id, float dt, bool defer_lighting = false,
                        const SpawnPreview* preview = nullptr);
    // The same in two steps for the client. Between them drawn_bone can already pose attachments for
    // the lights, so set_pose_view can use this frame's light positions before committing the GPU bones.
    void animate_spawns(UploadBatch& upload, const glm::vec3& camera_pos, const game::WorldState& world,
                        std::uint32_t hide_id, float dt, const SpawnPreview* preview);
    void pose_spawns(const FrameInfo& frame, UploadBatch& upload, bool defer_lighting);
    // `phase` splits it round the grass (ActorPhase); Translucent returns the ids the Opaque call found.
    const std::unordered_set<std::uint32_t>& draw_prepared(const FrameInfo& frame, const glm::mat4& view_proj,
                                                           const glm::vec3& camera_pos, const game::ViewDistance& view,
                                                           ActorPhase phase = ActorPhase::All);
    // The isometric camera's silhouette (shaders/actor_silhouette.frag): the prepared instances of the spawns `ids`
    // (the player, and its mount) as a flat colour where they are behind what is drawn already. Before
    // draw_prepared, after the zone and its objects, so the actors drawn after cover it where they are in sight.
    // `color` is linear, its alpha the strength.
    void draw_silhouette(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                         std::span<const std::uint32_t> ids, const glm::vec4& color);
    // The prepared instances' opaque and alpha-tested parts into shadow cascade `cascade` (the cascades from the
    // last set_lighting), between VkContext::begin_shadow_cascade and end_shadow_cascade.
    void draw_shadow(const FrameInfo& frame, std::uint32_t cascade);
    void draw_reflection(const FrameInfo& frame, const glm::mat4& vp, float height);
    void draw_layer(const FrameInfo& frame, std::uint32_t cascade, const glm::mat4* mirror, float height);
    // Whether a prepared instance stands within `radius` of `light`; and those that do into face `face` of the
    // light's shadow cube (render/point_shadows.h), between VkContext::begin_point_shadow and end_point_shadow, but
    // spawn `skip_spawn` (prepare_spawns' ids; 0 none) and, with `skip_around`, those whose bounds hold the light: a
    // body round the light it carries, or a spell's on it, would only black out the world. Both leave out those
    // `occluder` hides (render::point_shadow_hidden: the cached cube they are drawn over already holds nearer depths).
    bool any_in_reach(const glm::vec3& light, float radius, std::span<const float> occluder = {}) const;
    void draw_point_shadow(const FrameInfo& frame, const glm::vec3& light, float radius, std::uint32_t face,
                           std::uint32_t skip_spawn = 0, bool skip_around = false,
                           std::span<const float> occluder = {}, PointShadowTouched* touched = nullptr);
    // The shadow clip plane (CDisplay_SetShadowClipPlane: ShadowClipPlane x 5 + 10 units): only actors within `reach`
    // of `from` (the camera) cast shadows, into the cascades and the light cubes; 0 or less, all of them.
    void set_shadow_reach(const glm::vec3& from, float reach) {
        shadow_from_ = from;
        shadow_reach_ = reach;
    }
    // The view the frame's scene is drawn with, and whether shadows can take spawns this frame: prepare poses only
    // the instances that can show (actor_needs_pose). Until it is set, every instance is posed (the viewers).
    // The camera's view matrix (the world to the eye) an M2 creature's billboard bones face (ActorDraw::camera_view).
    void set_camera_view(const glm::mat4& view) { camera_view_ = view; }
    void set_pose_view(const glm::mat4& view_proj, bool sun, const PointShadowReach& points = {}) {
        pose_view_ = frustum_from(view_proj);
        pose_sun_ = sun;
        pose_points_ = points;
    }

    // Draws explicit instances (the model viewer).
    void draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
              const game::ViewDistance& view, std::span<const ActorDraw> actors);
    // An offscreen preview can drop a mesh it has replaced while older frames still draw it.
    void forget_preview_mesh(const assets::CharacterMesh& mesh);
    // Poses explicit instances into this frame's bone buffer, for draw_shadow and draw_prepared (draw in two halves).
    void prepare(const FrameInfo& frame, std::span<const ActorDraw> actors);

    // The local player's motion as its controller knows it (the world's spawn
    // has no speeds or water levels for it): drives its animation.
    struct PlayerMotion {
        bool valid = false;
        glm::vec3 velocity{0.0f}; // units per tick
        float speed_run = 0.0f;
        std::uint8_t feet_wet = 0, body_wet = 0;
        float speed_heading = 0.0f; // +0x8c
        bool attacking = false;     // __Attack (auto attack on)
        bool first_person = false;  // CDisplay::cameraType 0
        std::int32_t colliding_type = 0; // CollidingType +0x24 (6: on a ladder)
    };
    void set_player_motion(const PlayerMotion& m) { player_motion_ = m; }
    // The animation object's vf24 on a spawn drawn with a model (game::mechanics::is_jump_animation on its +0x10c0
    // as last chosen); nothing for a spawn not drawn yet.
    std::optional<bool> jump_animation_playing(std::uint32_t id) const;

    // The pose a spawn was last drawn in (read-only), for the mouse pick
    // (game/picking.h): its triangles in world space, each wound so that
    // normalize((v0 - v1) x (v2 - v1)) faces out of the front face (the zone
    // records' rule), and each bone that has a parent as (parent, bone) world
    // positions. False when the spawn was not drawn with a model last frame.
    struct SpawnPose {
        std::vector<glm::vec3> triangles; // 3 vertices each
        std::vector<std::pair<glm::vec3, glm::vec3>> bones;
        glm::vec3 center{0.0f}; // bounding sphere of the triangles
        float radius = 0.0f;
    };
    bool spawn_pose(std::uint32_t id, SpawnPose& out) const;
    // The radius about the model origin, at the model's scale, used for the frustum, the shadows' reach and the
    // picking pre-selection: the model's own or its dressed items' reach
    // (CharacterMesh::held_reach) when that is farther.
    static float bound_radius(const assets::CharacterModel& model, const assets::CharacterMesh* mesh);
    // An actor's bound_radius at the scale it is drawn at (a rider's is its mount's seat bone's), as prepare and
    // spawn_bounds use it.
    static float draw_radius(const ActorDraw& a);
    // The radius a spell's light must lie within for the actor to be its caster or target, left out of the light's
    // shadow (draw_point_shadow's skip_around): the model's own radius at the actor's own scale, never widened by
    // held items or a seat frame, so a light beside an actor is not taken as inside it.
    static float inside_radius(const ActorDraw& a);
    // Whether an actor about `center` (draw_radius `radius`, inside_radius `inside`) casts into a point light at
    // `light` of `light_radius`: within its reach, and with `skip_around` not lying within the actor.
    static bool casts_point_shadow(const glm::vec3& light, float light_radius, const glm::vec3& center, float radius,
                                   float inside, bool skip_around);
    // The same triangles in the spawn's own frame (about its position, unturned): a rigid model, such as a vehicle's
    // hull and deck, re-placed at another pose without posing it again (game/boats.h).
    bool spawn_local_triangles(std::uint32_t id, std::vector<glm::vec3>& out) const;
    // Where it was last drawn: the model origin and a generous radius (draw_radius), without posing it.
    bool spawn_bounds(std::uint32_t id, glm::vec3& origin, float& radius) const;
    // The model a spawn was last drawn with (nullptr when it was not), and a bone's world matrix in that pose
    // (the bone's frame: the matrix a held item or a model point hangs from); false when the spawn was not
    // drawn with a model or the bone is out of range.
    const assets::CharacterModel* drawn_model(std::uint32_t id) const;
    float drawn_alpha(std::uint32_t id) const; // 0 without a drawn actor
    // The model a spawn wears whether or not it was drawn (drawn_model's, else the one kept for a spawn hidden on
    // purpose, such as the player in first person); nullptr when it has none yet.
    const assets::CharacterModel* spawn_model(std::uint32_t id) const;
    // The model spawn `id`'s state holds (built, perhaps not drawn yet), or null.
    std::shared_ptr<const assets::CharacterModel> spawn_model_ptr(std::uint32_t id) const {
        auto it = spawns_.find(id);
        return it == spawns_.end() ? nullptr : it->second.model;
    }
    // /debug_anipack_play (Hailstone's debugging aid): spawn `id` plays `clip` on its whole body, looping, in place of
    // what it would play, while it is drawn with `model` and alive; a new action does not start meanwhile. A null clip
    // ends it. Every clip given is kept until the renderer goes: a layer may still be fading out of it.
    void set_debug_clip(std::uint32_t id, std::shared_ptr<const assets::AnimationClip> clip,
                        const assets::CharacterModel* model);
    // The dressed mesh it was drawn with (nullptr: none, or the model's default geometry).
    const assets::CharacterMesh* drawn_mesh(std::uint32_t id) const;
    // A bone's world matrix as last drawn. The skeleton is posed once per spawn per frame and kept (bone_cache_):
    // an actor's effects, its nameplate and spells on it each ask for bones of the same pose. Main thread only.
    bool drawn_bone(std::uint32_t id, int bone, glm::mat4& world) const;
    // First person keeps a local hand pose for attached effects only. It never joins drawing, shadows or picking.
    static bool keep_hand_pose(const game::WorldState& world, const game::Spawn& spawn, std::uint32_t hide_id,
                               bool first_person, bool otherwise_hidden);
    // While a replacement is dressing, keep only effects whose items are still in the same hand.
    static assets::CharacterMesh pending_hand_effects(const assets::CharacterMesh& old, const game::Appearance& look);
    const ActorDraw* hand_pose(std::uint32_t id) const {
        return id == player_id_ && hand_pose_ ? &*hand_pose_ : nullptr;
    }
    bool effect_bone(std::uint32_t id, int bone, glm::mat4& world) const;
    // The actor's own world matrix as last drawn (its place, turn and scale; the actor's vtable +0x2c4 matrix that
    // spell emitters on it take their axes from); false when it was not drawn.
    bool drawn_transform(std::uint32_t id, glm::mat4& world) const;
    // This render attempt's model pose, also for intentionally hidden/clipped actors; not visibility evidence.
    bool current_render_transform(std::uint32_t id, std::uint64_t frame, glm::mat4& world) const;
    bool pending_render_transform(std::uint32_t id, std::uint64_t frame) const;
    // current_render_transform's answer from one render attempt's poses: none unless `frame` is the attempt's
    // (prepared_frame) and the device's current frame (frames_begun); then a spawn's drawn pose (`drawn`, the
    // attempt's last_draws_), else the pose kept for a modeled spawn it did not draw (`undrawn`: hidden on purpose,
    // clipped or out of range).
    static bool render_attempt_transform(const std::unordered_map<std::uint32_t, ActorDraw>& drawn,
                                         const std::unordered_map<std::uint32_t, glm::mat4>& undrawn,
                                         std::uint64_t prepared_frame, std::uint64_t frames_begun, std::uint32_t id,
                                         std::uint64_t frame, glm::mat4& world);
    static ActorDraw render_pose(const game::Spawn& spawn, const assets::CharacterModel& model, const game::HeightTables* tables);
    // A model's part boundaries by pass (opaque, blended, additive) from its parts sorted by pass: the parts of pass p
    // are [offsets[p], offsets[p + 1]).
    template <class Parts>
    static std::array<std::size_t, 4> pass_offsets_of(const Parts& parts) {
        std::array<std::size_t, 4> offsets{};
        for (const auto& part : parts) ++offsets[static_cast<std::size_t>(part.pass) + 1];
        for (std::size_t i = 1; i < offsets.size(); ++i) offsets[i] += offsets[i - 1];
        return offsets;
    }
    // The parts drawn in `pass` (0 opaque, 1 blended, 2 additive): a faded actor draws its opaque parts in the
    // blended pass, ahead of its blended ones and in the same order, and none in the opaque pass. `fading_parts`, an
    // actor some of whose opaque parts may fade (a surface table of animated parts): the blended pass runs over its
    // opaque parts too, for part_in_pass to pick them.
    static std::pair<std::size_t, std::size_t> pass_part_range(const std::array<std::size_t, 4>& offsets, int pass,
                                                               bool faded, bool fading_parts = false) {
        const auto p = static_cast<std::size_t>(pass);
        std::size_t first = offsets[p], end = offsets[p + 1];
        if (faded && pass == 0) end = first;
        if ((faded || fading_parts) && pass == 1) first = 0;
        return {first, end};
    }
    // A shadow pass's draws for a mesh (draw_shadow, draw_point_shadow): one per opaque part, but consecutive parts
    // that read no texture there and whose index ranges join are one draw. The shadow shaders read the texture only
    // for alpha_ref above 0 (actor_shadow.frag, actor_point_shadow.frag); nothing else they read differs between
    // parts (the bone offset is the instance's, the pipeline has no culling), so a joined draw rasterises the same
    // triangles in the same order. Made once per mesh, in its parts' order.
    struct ShadowPart {
        std::uint32_t first_index = 0, index_count = 0;
        bool opaque = false; // in the opaque pass: the shadows draw no other
        float alpha_ref = 0.0f;
    };
    struct ShadowDraw {
        std::uint32_t first_index = 0, index_count = 0;
        std::uint32_t part = 0; // its first part: the texture and alpha test it is pushed with
    };
    static std::vector<ShadowDraw> shadow_draws_of(std::span<const ShadowPart> parts);
    // The order record draws the opaque pass in: the instances' indexes by their centres' distance from `camera`,
    // nearest first, so a character in front fills the depth first and the ones behind it are not shaded where it
    // covers them. Ties go by spawn id (`ids`, one per centre; empty: none), then by index: the same every frame and
    // every run. A centre whose distance is not finite goes last. Only the opaque pass: the blended and additive ones
    // keep prepared_'s order, which the picture depends on.
    static void opaque_order(std::span<const glm::vec3> centers, std::span<const std::uint32_t> ids,
                             const glm::vec3& camera, std::vector<std::size_t>& order);
    // record sweeps the opaque pass once per rasteriser state, each sweep in opaque_order, instead of setting the
    // cull mode and front face part by part: on AMD each change rolls the GPU context, and hundreds of rolls a frame
    // stalled the pass. The groups, in drawing order: one-sided parts of EQ-wound meshes, one-sided parts of EQG
    // (mirrored) meshes, then all two-sided parts, whose front face nothing reads (no culling; the actor shaders read
    // no gl_FrontFacing, the pipelines have no stencil or depth bias). Only depth ties between a part of one group
    // and a part of another can tell this order from the per-character one.
    static constexpr int kOpaqueStateGroups = 3;
    static int opaque_state_group(bool two_sided, bool eqg) { return two_sided ? 2 : eqg ? 1 : 0; }
    // Whether a part in pass_part_range's range for `pass` is drawn there: an opaque part fading on its own
    // (`part_faded`: an M2 batch's alpha under kActorSurfaceFadedAlpha) in the blended pass alone, ahead of the
    // blended parts as a faded actor's opaque parts are; any other in its range.
    static bool part_in_pass(int pass, bool opaque_part, bool actor_faded, bool part_faded) {
        return actor_faded || !opaque_part || part_faded == (pass != 0);
    }
    // The pose prepare_spawns keeps for a spawn it does not draw (render_attempt_transform's `undrawn`): its own
    // render pose, seated on its mount when the mount was drawn this attempt (`drawn`). False, leaving `world` alone,
    // without a model.
    static bool undrawn_transform(const game::Spawn& spawn, const assets::CharacterModel* model,
                                  const std::unordered_map<std::uint32_t, ActorDraw>& drawn,
                                  const game::HeightTables* tables, glm::mat4& world);
    // Actor vfFC(0): the authored head/name role's posed world translation.
    // Missing role metadata leaves the output alone and returns false.
    bool drawn_name_position(std::uint32_t id, glm::vec3& position) const;
    static bool name_position(const ActorDraw& actor, glm::vec3& position);
    // A bone's world matrix for an instance in its pose (the model viewer's draws).
    static bool bone_world(const ActorDraw& a, int bone, glm::mat4& world);
    // An instance's own world matrix (drawn_transform's, for the model viewer's draws).
    static glm::mat4 draw_matrix(const ActorDraw& a) { return instance_matrix(a); }
    // Seats `rider` on `mount` as it is posed (PlayerClient_AttachRiderToMount): on the mount's dag 0xe
    // (CharacterModel::mount_point_bone). False, leaving the rider as it is, when the mount has no such dag.
    static bool seat_rider(const ActorDraw& mount, ActorDraw& rider, const game::HeightTables* tables);
    // The top of a seated rider (attached by seat_rider): its model's rest-pose top in the mount's bone frame it is
    // drawn in, where a standing actor's is its spawn's place plus that top. False when `a` is not seated.
    static bool rider_top(const ActorDraw& a, glm::vec3& top);
    // The same for a spawn as it was last drawn; false when it was not drawn seated on a mount.
    bool drawn_rider_top(std::uint32_t id, glm::vec3& top) const;
    // The bone frames of an instance before skinning (its clip blended with the previous one; the upper body's
    // bones from upper_clip when it has one), model space.
    static void pose_bones(const ActorDraw& a, std::vector<assets::BonePose>& local,
                           std::vector<assets::BonePose>& previous, std::vector<glm::mat4>& world);
    static PoseInput pose_input(const ActorDraw& a); // what pose_bones poses
    // /debug_animinfo: describe_pose of the spawn as last drawn (render/actor_layers.h), empty when it was not drawn.
    // Main thread only.
    std::vector<std::string> describe_animation(std::uint32_t id) const;
    // /debug_animtrace: one line of the spawn as last drawn (describe_clips, its position and heading), empty when it
    // was not drawn.
    std::string trace_animation(std::uint32_t id) const;
    // drawn_bone's pose of one spawn: model-space bones and the instance matrix, posed as bone_world poses them
    // when not valid, then read until marked stale. local/previous: pose_bones' scratch.
    struct BonePoseCache {
        std::vector<glm::mat4> bones;
        glm::mat4 instance{1.0f};
        bool valid = false;
    };
    static bool cached_bone_world(const ActorDraw& a, int bone, BonePoseCache& cache,
                                  std::vector<assets::BonePose>& local, std::vector<assets::BonePose>& previous,
                                  glm::mat4& world);
    // One instance of prepare's to pose: actors[actor] with `mesh`, into its slice [first, first + count) of the
    // frame's bones.
    enum class PosePriority { Focus, Visible, Equipment, Shadow };
    // Equipment vertices in the input space of each bone they follow. Built once per GPU mesh.
    struct EquipmentBox {
        std::uint16_t bone;
        glm::vec3 lo, hi;
    };
    static std::vector<EquipmentBox> equipment_boxes(const assets::CharacterMesh& mesh);
    static float posed_radius(std::span<const EquipmentBox> boxes, std::span<const glm::mat4> bones,
                              glm::vec3 center, float body, float broad);
    struct PoseJob {
        std::size_t actor = 0;
        const assets::CharacterMesh* mesh = nullptr;
        std::uint32_t first = 0, count = 0;
        bool posed = false;
        PosePriority priority = PosePriority::Visible;
        glm::mat4* local_cache = nullptr;
        bool reuse = false;
    };
    // Assign slices within capacity. A rejected job gets first == capacity and no slice.
    static std::uint32_t fit_poses(std::span<PoseJob> jobs, std::uint32_t capacity);
    // Poses, skins (the mesh's skin bones after the skeleton's) and places each job's instance into its own slice of
    // `bones`, on the workers (core::parallel_for). A job whose skin bindings fail, or that makes other than `count`
    // bones, is left posed false and its slice unwritten.
    static void pose_instances(std::span<const ActorDraw> actors, std::span<PoseJob> jobs, std::span<glm::mat4> bones);
    // Whether it stands: drawn in its stand (P01) or idle (O01) clip, or the rest pose; eqgame's STND and IDLE
    // animations (app/actor_emitters.h: the model emitters those start). False when it was not drawn.
    static bool standing(const ActorDraw& a);
    bool drawn_standing(std::uint32_t id) const;
    // Whether the actor drawn last was playing the clip `code` (its whole body or its upper body), and how far in.
    bool drawn_playing(std::uint32_t id, std::string_view code, float& time) const;
    static bool playing(const ActorDraw& a, std::string_view code, float& time);
    // The clip the actor drawn last played with its whole body, its time and loop, and its drawn scale; false when it
    // was not drawn or had no clip.
    // Whether an instance's parts take their look from its clips (an M2 creature's: AnimationClip::part_looks): its
    // clip names some, or the clip it is blending out of does. Such an instance has surface records of its own.
    static bool takes_clip_looks(const ActorDraw& a);
    // Whether the part of material animation `animation` is one: its clip names it, or the clip it blends out of. It is
    // then drawn on the clip's M2 sequence, blended from the one it leaves.
    static bool clip_names_part(const ActorDraw& a, const assets::MaterialAnimation* animation);
    // `from`: the M2 sequence it blends out of (assets::clip_blend_from), or nullopt.
    bool drawn_clip(std::uint32_t id, const assets::AnimationClip*& clip, float& time, bool& loop, float& scale,
                    std::optional<assets::SequenceBlend>& from) const;

    // Before the renderer goes with its zone (ClientApp::unload_zone): what the next zone's may keep (see Kept).
    // Waits for the GPU to go idle; the renderer draws no characters afterwards.
    std::unique_ptr<Kept> release_kept();

    const ActorRenderStats& stats() const { return stats_; }
    // The scene light and point lights (render/scene_lighting.h), classic or modern; classic_full_bright until set.
    void set_lighting(const SceneLighting& l) { lighting_ = l; }
    // Uploads the lighting with the material table built by prepare_spawns for this frame.
    void upload_lighting(const FrameInfo& frame);
    // Shared scene clock for animated material textures, including held items and preview models.
    void set_time(double seconds) { texture_time_ms_ = static_cast<std::uint64_t>(std::max(0.0, seconds) * 1000.0); }
    const assets::CharacterLibrary& library() const { return *library_; }

private:
    ActorRenderer(VkContext& vk, std::shared_ptr<const assets::CharacterLibrary> library, bool scene);
    void ensure_bones(std::size_t slot, std::uint32_t count);
    void ensure_descriptors(std::size_t slot);
    // The scene renderer's Character Lamp Light records, one buffer per frame slot (render/actor_lamps.h).
    void create_lamp_buffers();
    // This frame's records (upload_lighting) where Fast can run: the modern lighting, the zone's grid shared, the
    // lamps lit. False, nothing written, elsewhere: the draws take the exact pipelines.
    bool write_lamp_records(const FrameInfo& frame);
    void write_buffer(std::size_t slot, std::uint32_t binding, VkBuffer buffer);
    enum class Pass : std::uint8_t { Opaque, Blended, Additive };
    struct Part {
        std::uint32_t first_index = 0;
        std::uint32_t index_count = 0;
        std::uint32_t texture = 0;
        std::vector<std::uint32_t> frames;
        std::uint32_t frame_delay_ms = 0;
        Pass pass = Pass::Opaque;
        float alpha_ref = 0.0f;
        float opacity = 1.0f;
        std::uint32_t tint = 0; // 0xAARRGGBB, high byte 0 = none
        std::uint32_t texture2 = 0xffffffffu; // SkinMeshLuclin's tinted second layer, or none
        std::uint32_t normal_map = 0, rough_map = 0; // a texture pack's maps' slots (0 = none)
        ActorSurface surface; // native EQG armor maps and highlight; other materials keep the old path
        bool native_surface = false;
        // An M2 batch's colour, transparency and texture motion, sampled into its surface record each frame.
        std::shared_ptr<const assets::MaterialAnimation> animation;
        bool two_sided = false;
        bool fog = true;
        bool lit = true;
    };
    struct GpuModel {
        Buffer vertices;
        Buffer indices;
        std::vector<EquipmentBox> equipment;
        std::vector<Part> parts;
        std::array<std::size_t, 4> pass_offsets{}; // sorted part boundaries, including the final end
        // shadow_draws_of(parts): the shadow passes' draws, for an instance none of whose parts can be hidden.
        std::vector<ShadowDraw> shadow_draws;
        // A part has an animated material (an M2 batch's), whose alpha can hide it in a frame (part_hidden): the
        // shadows then go part by part.
        bool hides_parts = false;
        bool used = false; // drawn since the renderer was made (release_kept keeps only these)
        std::uint64_t last_frame = 0; // VkContext::frames_begun() when last drawn or put up
        std::uint32_t last_ms = 0;    // now_ms_ then
        bool capacity_blocked = false; // a texture exists but the descriptor array was full
    };
    // A texture's slot (0: none, drawn white), with the names reading it looked up in the library
    // (assets::CharacterLookups): a zone archive defining one of them may give another image.
    struct TextureSlot {
        std::uint32_t slot = 0;
        assets::CharacterLookups::Names lookups;
        bool capacity_blocked = false;
        std::shared_ptr<const assets::PackMipSource> source{};
    };
    // A spawn's plays of the slots an animation pack gives sets (docs/research/animation-packs.md "Variety"): one
    // play per OP_Animation the spawn receives (Spawn::action_seq), the choice the same however often it is asked
    // during that play. Each slot keeps its own count; a Hailstone extension, look-only.
    class SpawnPackPlays final : public assets::PackChooser {
    public:
        explicit SpawnPackPlays(std::minstd_rand& rng) : rng_(&rng) {}
        void set_play(std::uint32_t seq) { seq_ = seq; }
        const std::string* choose(std::string_view slot, const assets::PackSet& set) const override;
    private:
        struct Slot {
            bool started = false;
            std::uint32_t seq = 0, singles = 0, next_combo = 0, sequence = 0;
            std::string chosen;
        };
        std::minstd_rand* rng_;
        std::uint32_t seq_ = 0;
        mutable std::map<std::string, Slot, std::less<>> slots_;
    };
    struct DebugClip {
        std::shared_ptr<const assets::AnimationClip> clip;
        const assets::CharacterModel* model = nullptr;
        bool fresh = true; // not started yet: asked again, it plays from its start
    };
    std::unordered_map<std::uint32_t, DebugClip> debug_clips_;
    std::vector<std::shared_ptr<const assets::AnimationClip>> debug_clips_kept_;
    struct SpawnState {
        std::shared_ptr<const assets::CharacterModel> model;
        std::uint64_t incarnation = 0;
        std::shared_ptr<const assets::CharacterMesh> mesh; // current appearance, or null
        game::Appearance appearance;
        bool dressed = false;
        FirstAppearance initial{};
        game::SpawnAnimState anim; // the original's animation choice state
        const assets::AnimationClip* motion_clip = nullptr; // the movement clip last asked
        ActorLayers layers; // the two bone groups and the action playing (OP_Animation)
        bool new_style = false; // the new-style animation object drew it last
        bool seen = false;
        std::shared_ptr<SpawnPackPlays> pack_plays; // made when the spawn first plays a pack's set
        // Drawn alive last frame (not a corpse, not lying down): a visible living -> dead transition plays the fall,
        // even when the model changes in the same frame.
        bool drawn_alive = false;
        // Not drawn on purpose (prepare_spawns): kept only so the look it wears is not freed; drawn again, it
        // starts as a new state.
        bool hidden = false;
        std::uint32_t action_seq = 0;
        bool action_seq_known = false;
    };
    // Each bone's group for a model (game::classic_bone_group / new_style_bone_group by its skeleton).
    const std::vector<std::uint8_t>& bone_groups(const assets::CharacterModel& model);
    std::unordered_map<const assets::CharacterModel*, std::vector<std::uint8_t>> bone_groups_;

    // An instance's placement.
    static glm::mat4 instance_matrix(const ActorDraw& a);

    // A texture a part draws with, and how it is read (a colour texture, or a texture pack's map of `name`).
    struct TextureRef {
        std::string name;
        bool masked = false;
        TextureUse use = TextureUse::Color;
        std::optional<assets::TextureMap> map;
        bool environment = false; // a DDS cube converted to an octahedral 2D texture
        std::shared_ptr<const std::string> item_archive{};
        std::string key() const; // texture_slots_'s
    };
    // A texture read for the GPU: the image as it goes up as `use` (a colour texture's mips built already), or
    // nullopt with the reason; and the names reading it looked up in the library.
    struct ReadTexture {
        std::shared_ptr<const assets::PackMipSource> source;
        std::optional<assets::Image> image;
        TextureUse use = TextureUse::Data;
        std::string error;
        assets::CharacterLookups::Names lookups;
    };
    // The CPU half of putting a mesh on the GPU: its vertices as the shaders take them, its parts with the textures
    // they name, and the textures read for it so far (by TextureRef::key).
    struct MeshPlan {
        struct PartPlan {
            Part part; // all but its texture slots
            bool packed_normal = false, glow = false;
            std::vector<TextureRef> frames;
            TextureRef normal, rough;
            std::optional<TextureRef> texture2;
            std::optional<TextureRef> native_normal, auxiliary_surface, coverage, secondary;
        };
        std::vector<std::byte> vertices;
        std::vector<EquipmentBox> equipment;
        std::vector<PartPlan> parts;
        std::unordered_map<std::string, ReadTexture> textures;
    };
    static MeshPlan plan_mesh(const assets::CharacterMesh& mesh);
    // Reads a texture through the library's thread-safe calls (any thread).
    static ReadTexture read_texture(const assets::CharacterLibrary& library, const TextureRef& ref, bool stream);
    // The other half, on the main thread: the mesh's buffers and new textures join `upload`.
    const GpuModel* install(const assets::CharacterMesh& mesh, MeshPlan& plan, UploadBatch& upload);
    // A texture's slot: the one it has, else one for the plan's image, else read here.
    std::uint32_t slot_for(const TextureRef& ref, MeshPlan& plan, UploadBatch& upload);

    // A new appearance built on the worker for a spawn: what it was asked for, the dressed mesh, and its plan.
    struct Dressing {
        std::shared_ptr<const assets::CharacterModel> model;
        game::Appearance appearance;
        std::shared_ptr<const assets::CharacterMesh> mesh;
        std::optional<MeshPlan> plan;
        ClaimHold held;    // the textures this job claimed: given back if it is dropped before they are installed
        int deferred = 0;  // frames it waited for a texture another job is reading
        bool applied = false; // the first subscriber already paid for this install
        std::optional<std::uint64_t> deferred_frame; // a crowd waiting for a texture counts once per frame
    };
    // The worker's job: touches nothing of the renderer's but `claims`, and the library through its locked calls.
    static Dressing dress_off_thread(const assets::CharacterLibrary& library,
                                     std::shared_ptr<const assets::CharacterModel> model,
                                     const game::Appearance& appearance, std::shared_ptr<TextureClaims> claims,
                                     std::shared_ptr<const assets::CharacterMesh> cached, bool stream);
    // A texture the plan needs that has no slot, is not in the plan and is pending with another job (TextureClaims):
    // installing now would decode it here, on the main thread.
    bool waits_for_claimed(const MeshPlan& plan) const;
    // Asks the worker (started on first use) for a spawn's appearance; supersedes the spawn's request before.
    void request_dress(std::uint32_t id, const std::shared_ptr<const assets::CharacterModel>& model,
                       const game::Appearance& appearance, core::JobPriority priority,
                       std::shared_ptr<const assets::CharacterMesh> cached);
    // Stops the worker (waiting for the appearance it is building) and forgets what it finished.
    void stop_dresser();
    std::shared_ptr<TextureClaims> claims_;
    ActorDressQueue<Dressing>::Ready ready_; // done, waiting for a frame's budget
    // The appearances applied so far by model and look: a spawn asking for one again (coming back past the actor
    // clip, a crowd in the same uniform) takes it at once. Holds the model, its key's object.
    struct Looks {
        std::shared_ptr<const assets::CharacterModel> model;
        std::optional<assets::HandPoints> hands;
        std::vector<std::pair<game::Appearance, std::shared_ptr<const assets::CharacterMesh>>> looks;
    };
    std::unordered_map<const assets::CharacterModel*, Looks> looks_;
    // Frees the looks no spawn wears that have not been drawn for kLookIdleMs (render/look_eviction.h): their meshes
    // and buffers. Shared textures go only when no remaining model reads their slot.
    // Swept every kLookSweepMs, from prepare_spawns.
    void evict_idle_looks();
    // Frees the texture slots no model reads (when `reclaim_first`), then retries capacity-blocked models
    // (render/look_eviction.h), at most kMaxWornRetries worn ones a sweep.
    void evict_unused_textures(bool reclaim_first);
    static constexpr std::size_t kMaxWornRetries = 1;
    std::uint32_t last_look_sweep_ms_ = 0;
    const std::shared_ptr<const assets::CharacterMesh>* applied_look(const assets::CharacterModel& model,
                                                                     const game::Appearance& a) const;
    // Stopped (stop_dresser) first thing in the destructor and release_kept. Its jobs hold their own references.
    std::unique_ptr<ActorDressQueue<Dressing>> dresser_;
    // The mesh on the GPU; a new one's buffers and textures join `upload`, which the caller submits before the
    // frame's commands use them.
    const GpuModel* gpu_model(const assets::CharacterMesh& mesh, UploadBatch& upload);
    // prepare with the frame's uploads so far in `upload` (submitted here, once, before the descriptors are written).
    void prepare(const FrameInfo& frame, std::span<const ActorDraw> actors, UploadBatch& upload,
                 bool defer_lighting = false);
    const assets::CharacterMesh& default_mesh(const assets::CharacterModel& model);
    // A texture pack's normal or roughness map for the texture `name` (assets/texture_overrides.h), 0 = none.
    std::uint32_t map_slot(const std::string& name, assets::TextureMap map, UploadBatch& upload);
    std::uint32_t texture_slot(const std::string& name, bool masked, UploadBatch& upload,
                               TextureUse use = TextureUse::Color);
    // Writes the textures added since into `slot`'s set (not the other's: its frame may be in flight).
    void rebuild_descriptors(std::uint32_t slot);
    VkDescriptorSet frame_set(const FrameInfo& frame); // the frame's set, brought up to date first
    void create_pipelines(const std::filesystem::path& shader_dir);
    // The view records' table, its set layout, pool and a set per frame slot (render/actor_constants.h).
    void create_view_sets();
    // `view` as the record the draws after it read (set 3 at its offset): a new record of this frame's table, or the
    // last one when it holds the same view. False, logged once, when the table is full: the caller draws nothing.
    // Draws are recorded on one thread at a time (the actors' lane), as the bone and surface tables assume.
    bool bind_view(const FrameInfo& frame, const ActorView& view);
    // Passes [first_pass, end_pass) of Pass.
    void record(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                const game::ViewDistance& view, int first_pass = 0, int end_pass = 3);

    struct Prepared {
        const GpuModel* gpu = nullptr;
        bool fallback = false; // visible instance whose bones could not be drawn
        std::uint32_t bone_offset = 0;
        std::uint32_t surface_offset = 0; // the model's first record in this frame's surface table; 0: old path
        bool eqg = false;
        glm::vec3 center{0.0f}; // the model origin and its bounding radius at its scale
        float radius = 0.0f;
        float inside_radius = 0.0f; // inside_radius: whether a spell's light lies within it
        float body_radius = 0.0f; // the body's draw radius including any stretch from the mount
        float alpha = 1.0f;
    };
    std::vector<Prepared> prepared_;
    PointCasterLists point_casters_;
    std::vector<std::uint8_t> seen_; // record's: which prepared_ show in its view
    // record's opaque_order input and result, kept so a frame allocates nothing for them.
    std::vector<glm::vec3> opaque_centers_;
    std::vector<std::size_t> opaque_order_;
    std::optional<glm::mat4> seen_view_; // opaque and translucent draws usually share a view
    std::vector<std::uint32_t> prepared_ids_; // prepare_spawns' spawns, for draw_prepared
    using SpawnEntry = decltype(game::WorldState::spawns)::value_type;
    std::vector<const SpawnEntry*> spawn_order_, rider_order_; // prepare_spawns scratch
    std::vector<ActorDraw> spawn_draws_; // prepare_spawns scratch

    VkContext& vk_;
    SceneLighting lighting_ = classic_full_bright();
    std::unique_ptr<FrameBuffers> lighting_buffers_; // SceneLighting and armor surfaces per frame (binding 1)
    std::vector<std::byte> lighting_data_; // only the used surface-table prefix is copied each frame
    // Per record of this frame's surface table: its part is not drawn (an animated alpha under
    // kActorSurfaceUnseenAlpha). Record 0 (the old path) is never hidden.
    std::vector<std::uint8_t> surface_hidden_;
    bool part_hidden(const Prepared& p, std::size_t part_index) const {
        return p.surface_offset != 0 && surface_hidden_[p.surface_offset + part_index] != 0;
    }
    // Per record: an opaque part whose animated alpha is under kActorSurfaceFadedAlpha, drawn in the blended pass.
    std::vector<std::uint8_t> surface_faded_;
    bool part_faded(const Prepared& p, std::size_t part_index) const {
        return p.surface_offset != 0 && surface_faded_[p.surface_offset + part_index] != 0;
    }
    bool surface_capacity_reported_ = false;
    std::unordered_map<const GpuModel*, std::uint32_t> surface_offsets_; // prepare()'s per-mesh tables, reused
    std::shared_ptr<const assets::CharacterLibrary> library_;
    // The world's racedata tables, kept from poll_models or prepare_spawns for live model codes.
    std::shared_ptr<const game::HeightTables> height_tables_;
    ActorRenderStats stats_;

    std::unordered_map<const assets::CharacterMesh*, GpuModel> models_;
    // Keeps meshes uploaded to the GPU alive (model defaults and appearances).
    std::unordered_map<const assets::CharacterMesh*, std::shared_ptr<const assets::CharacterMesh>> mesh_refs_;
    std::unordered_map<const assets::CharacterModel*, std::shared_ptr<const assets::CharacterMesh>> default_meshes_;
    double build_budget_ms_ = kBuildBudgetMs;
    ActorModelQueue model_queue_;
    std::optional<ModelChoice> lookup_model(const game::Spawn& spawn, bool defer,
                                            core::JobPriority urgency = core::JobPriority::Normal);
    // choose_model's extension models by race, gender and texture (race << 16 | gender << 8 | texture); a choice with
    // no model: the game's.
    std::unordered_map<std::uint32_t, ModelChoice> by_look_;
    // set_spawn_model's models, by spawn id.
    std::unordered_map<std::uint32_t, ModelChoice> by_spawn_;
    std::unordered_map<std::uint32_t, std::uint32_t> item_swaps_; // set_item_swap's: IT<from> -> IT<to>
    // prepare_spawns' spawns whose actor draws nothing: empty, or past the actor clip (no box either).
    std::vector<std::uint32_t> empty_ids_;
    float actor_clip_ = 0.0f; // set_actor_clip
    const std::unordered_set<std::uint32_t>* hidden_ = nullptr; // set_hidden_spawns
    std::unordered_map<std::uint32_t, SpawnState> spawns_;
    std::unordered_set<std::uint32_t> drawn_;
    std::unordered_map<std::uint32_t, ActorDraw> last_draws_; // the spawns drawn last frame, for spawn_pose
    std::optional<ActorDraw> hand_pose_; // same lifetime as last_draws_, never itself a drawn actor
    std::optional<assets::CharacterMesh> pending_hands_;
    std::unordered_map<std::uint32_t, glm::mat4> undrawn_transforms_; // current poses absent from last_draws_
    std::unordered_set<std::uint32_t> pending_transforms_; // known spawns still waiting on their model this frame
    std::uint64_t current_render_frame_ = 0;
    // drawn_bone's poses of last_draws_, by spawn. An entry is marked stale when its spawn's last_draws_ entry is
    // written, and keeps its storage for the next pose.
    mutable std::unordered_map<std::uint32_t, BonePoseCache> bone_cache_;
    // When prepare_spawns last dropped the entries of spawns not drawn (the display clock), and how often it does.
    std::uint32_t last_bone_sweep_ms_ = 0;
    static constexpr std::uint32_t kBoneCacheSweepMs = 1000;
    mutable std::vector<assets::BonePose> bone_local_, bone_previous_; // pose_bones' scratch for drawn_bone
    std::unordered_map<std::uint32_t, std::pair<glm::vec3, float>> last_spawn_poses_; // their spawns' place, heading
    PlayerMotion player_motion_;
    std::uint32_t now_ms_ = 0; // the display clock
    std::uint64_t texture_time_ms_ = 0;
    std::optional<glm::mat4> camera_view_; // set_camera_view's
    double clock_ = 0.0;
    float skipped_seconds_ = 0.0f;
    std::minstd_rand rng_{0x5eed};

    struct Detail {
        std::shared_ptr<const assets::PackMipSource> source;
        Texture image{};
        float distance = 0;
        bool wanted = false, failed = false;
    };
    bool stream_actors_ = false;
    glm::vec3 stream_eye_{};
    std::unordered_map<std::uint32_t, Detail> detail_;
    std::future<std::optional<assets::Image>> detail_read_;
    std::shared_ptr<const assets::PackMipSource> pending_source_;
    std::uint32_t pending_slot_ = 0;
    std::uint64_t next_detail_plan_ = 0;
    void stream_detail(std::span<const ActorDraw> actors, UploadBatch& upload);
    void drop_detail(std::uint32_t slot, Detail& detail);
    std::vector<Texture> textures_; // a freed slot holds no image (drawn white) until it is used again
    std::vector<std::uint32_t> free_textures_;
    std::unordered_map<std::string, TextureSlot> texture_slots_;
    // The models of the default meshes made for spawns, kept alive with them (default_meshes_ is keyed by address).
    std::unordered_map<const assets::CharacterModel*, std::shared_ptr<const assets::CharacterModel>> model_refs_;
    // A texture into a slot (a freed one first); nullopt when the array is full.
    std::optional<std::uint32_t> add_texture(UploadBatch& upload, const assets::Image& image, TextureUse use);
    // Takes `kept` over, then frees what this renderer's library would not hand out the same.
    void adopt(Kept& kept);
    void free_model(GpuModel& g);
    void retire_model(GpuModel& g);
    std::uint32_t max_textures_ = 0;
    std::array<std::uint32_t, VkContext::kFramesInFlight> descriptor_capacity_{};
    std::array<std::uint32_t, VkContext::kFramesInFlight> descriptor_textures_{}; // textures written into each set

    // Each frame's bones, then from kMaxBones on each instance's bones a frame ago at the same place (actor.vert's
    // motion; this frame's where none were kept).
    static constexpr std::uint32_t kMaxBones = 65536;
    std::array<Buffer, VkContext::kFramesInFlight> bones_{};
    // The bones drawn per motion_key, this frame's and the last frame's, and the frame's two halves of the buffer
    // built on the CPU before they are copied in (kept from frame to frame, so they are not reallocated).
    BoneHistory bone_history_;
    struct DistantPose {
        const assets::CharacterModel* model = nullptr;
        const assets::CharacterMesh* mesh = nullptr;
        const assets::AnimationClip* clip = nullptr;
        std::uint64_t frame = 0;
        std::uint32_t sampled = 0;
        std::vector<glm::mat4> bones;
    };
    std::unordered_map<std::uint64_t, DistantPose> distant_poses_;
    std::vector<glm::mat4> staged_bones_;
    // prepare's instances to pose, each with its slice of staged_bones_ (kept for its memory).
    std::vector<PoseJob> pose_jobs_;
    std::uint32_t player_id_ = 0, target_id_ = 0;
    static constexpr std::size_t kPoseGrain = 4; // instances a worker takes at a time
    bool scene_ = true;
    std::array<void*, VkContext::kFramesInFlight> bones_mapped_{};

    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    std::array<VkDescriptorPool, VkContext::kFramesInFlight> pools_{};
    std::array<VkDescriptorSet, VkContext::kFramesInFlight> sets_{};
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    std::unique_ptr<FrameBuffers> view_buffers_; // kMaxActorViews records of kActorViewStride bytes per frame slot
    VkDescriptorSetLayout view_set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool view_pool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, VkContext::kFramesInFlight> view_sets_{};
    std::uint64_t views_frame_ = 0; // VkContext::frames_begun() the table's records are of
    std::uint32_t views_used_ = 0;
    ActorView last_view_;
    bool views_full_reported_ = false;
    VkPipeline pipelines_[3]{};
    // The same with actor.frag's kLampSum (the scene's renderer only), drawn in a frame whose records were written.
    VkPipeline lamp_pipelines_[3]{};
    std::array<Buffer, VkContext::kFramesInFlight> lamp_buffers_{};
    std::array<std::byte*, VkContext::kFramesInFlight> lamp_mapped_{};
    std::optional<std::uint64_t> lamp_records_frame_; // VkContext::frames_begun() of the last records written
    ActorLampSum lamp_sum_;
    ActorLampRecord lamp_record_{}; // built here, then copied into the mapped buffer (write-only memory)
    VkPipeline mirror_pipeline_ = VK_NULL_HANDLE;
    VkPipeline shadow_pipeline_ = VK_NULL_HANDLE;
    VkPipeline silhouette_pipeline_ = VK_NULL_HANDLE; // draw_silhouette
    glm::vec3 shadow_from_{0.0f};
    float shadow_reach_ = 0.0f;
    std::optional<Frustum> pose_view_; // set_pose_view
    bool pose_sun_ = true;
    PointShadowReach pose_points_;
    VkPipeline point_shadow_pipeline_ = VK_NULL_HANDLE;

public:
    struct Kept {
        VkContext* vk = nullptr;
        std::unordered_map<const assets::CharacterMesh*, GpuModel> models;
        std::unordered_map<const assets::CharacterMesh*, std::shared_ptr<const assets::CharacterMesh>> mesh_refs;
        std::unordered_map<const assets::CharacterModel*, std::shared_ptr<const assets::CharacterMesh>> default_meshes;
        std::unordered_map<const assets::CharacterModel*, std::shared_ptr<const assets::CharacterModel>> model_refs;
        std::vector<Texture> textures; // slot 0 is the plain white one
        std::unordered_map<std::string, TextureSlot> texture_slots;
        Kept() = default;
        Kept(const Kept&) = delete;
        Kept& operator=(const Kept&) = delete;
        ~Kept();
    };
};

} // namespace hailstone::render
