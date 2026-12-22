#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>

#include "render/actor_model.h"
#include "render/rhi.h"

namespace hailstone::assets { struct AnimationClip; struct SequenceBlend; }

namespace hailstone::render {

class Renderer;
struct ActorDraw;

// One per zone. The renderer must outlive the actors. Models, appearances and texture
// pixels are prepared on a worker. Only the renderer thread creates and releases handles.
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
    std::optional<bool> jump_animation_playing(std::uint32_t id) const;

    void poll_models(const std::shared_ptr<const game::HeightTables>& tables);
    std::optional<ActorModelQueue::Choice> request_model(const game::Spawn& spawn,
                                                        core::JobPriority urgency = core::JobPriority::Normal);
    // Immediate lookup for synchronous viewer setup, preview changes and mount linking.
    ActorModelQueue::Choice inspect(const game::Spawn& spawn);

    // These include off-camera actors within the actor clip, so collision doesn't depend on camera orientation.
    const assets::CharacterModel* drawn_model(std::uint32_t id) const;
    bool drawn_transform(std::uint32_t id, glm::mat4& world) const;
    bool drawn_bone(std::uint32_t id, int bone, glm::mat4& world) const;
    // What the actors' effects (app/actor_emitters.h, app/actor_glows.h) read, as render::ActorRenderer's of the same
    // names: the dressed mesh (its emitters and glows), whether it stands, whether it plays clip `code` and how far
    // in, and its whole body's clip with its time, loop, scale and the M2 sequence it blends out of.
    const assets::CharacterMesh* drawn_mesh(std::uint32_t id) const;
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

    // Absolute scene time. Submit the draws before the next append, which retires the
    // previous frame's skinned vertex buffer.
    void append(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj, const glm::vec3& eye,
                const game::WorldState& world, std::uint32_t hidden_id, double seconds, bool modern = false);
    // Model tools only. Resolve explicit immutable meshes and materials synchronously, retaining
    // their uploads for this batch. As with append, submit the draws before the next call.
    void append_models(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj,
                       std::span<const ActorDraw> models, double seconds, bool modern);
    bool ready() const; // All requested looks settled, including absent models.
    std::size_t instances() const; // Visible actors emitted by the last append.
    void wait_idle(); // Loading tools and tests only. The next append collects completed work.

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace hailstone::render
