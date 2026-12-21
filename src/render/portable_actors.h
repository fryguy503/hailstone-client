#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>

#include "render/actor_model.h"
#include "render/rhi.h"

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
