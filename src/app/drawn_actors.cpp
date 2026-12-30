#include "app/drawn_actors.h"

#include "game/world_state.h"
#include "render/actor_renderer.h"
#include "render/portable_actors.h"

namespace hailstone::app {

render::ActorModelQueue::Choice VulkanDrawnActors::choose_model(const game::Spawn& spawn) const {
    return actors_.choose_model(spawn);
}

DrawnActors::Model VulkanDrawnActors::ready_model(const game::Spawn& spawn) const { return actors_.ready_model(spawn); }

const assets::CharacterModel* VulkanDrawnActors::drawn_model(std::uint32_t id) const { return actors_.drawn_model(id); }

std::vector<std::string> VulkanDrawnActors::describe_animation(std::uint32_t id) const {
    return actors_.describe_animation(id);
}

std::string VulkanDrawnActors::trace_animation(std::uint32_t id) const { return actors_.trace_animation(id); }

render::HeadLook VulkanDrawnActors::drawn_look(std::uint32_t id) const { return actors_.drawn_look(id); }

bool VulkanDrawnActors::drawn_transform(std::uint32_t id, glm::mat4& world) const {
    return actors_.drawn_transform(id, world);
}

bool VulkanDrawnActors::drawn_bone(std::uint32_t id, int bone, glm::mat4& world) const {
    return actors_.drawn_bone(id, bone, world);
}

bool VulkanDrawnActors::name_position(std::uint32_t id, glm::vec3& position) const {
    return actors_.drawn_name_position(id, position);
}

bool VulkanDrawnActors::rider_top(std::uint32_t id, glm::vec3& top) const { return actors_.drawn_rider_top(id, top); }

bool VulkanDrawnActors::drawn(std::uint32_t id, Drawn& out) const {
    if (const auto* hands = actors_.hand_pose(id)) {
        out = {hands->mesh, render::ActorRenderer::standing(*hands), 1.0f, true};
        return out.mesh != nullptr;
    }
    out = {actors_.drawn_mesh(id), actors_.drawn_standing(id), actors_.drawn_alpha(id), false};
    return out.mesh != nullptr;
}

bool VulkanDrawnActors::bounds(std::uint32_t id, glm::vec3& center, float& radius) const {
    return actors_.spawn_bounds(id, center, radius);
}

bool VulkanDrawnActors::bone(std::uint32_t id, int bone, glm::mat4& world) const {
    return actors_.effect_bone(id, bone, world);
}

bool VulkanDrawnActors::playing(std::uint32_t id, std::string_view code, float& time) const {
    if (const auto* hands = actors_.hand_pose(id)) return render::ActorRenderer::playing(*hands, code, time);
    return actors_.drawn_playing(id, code, time);
}

bool VulkanDrawnActors::clip(std::uint32_t id, const assets::AnimationClip*& clip, float& time, bool& loop,
                              float& scale, std::optional<assets::SequenceBlend>& from) const {
    return actors_.drawn_clip(id, clip, time, loop, scale, from);
}

render::ActorModelQueue::Choice PortableDrawnActors::choose_model(const game::Spawn& spawn) const {
    return actors_.inspect(spawn);
}

DrawnActors::Model PortableDrawnActors::ready_model(const game::Spawn& spawn) const {
    const auto choice = actors_.request_model(spawn);
    return choice ? choice->model : nullptr;
}

const assets::CharacterModel* PortableDrawnActors::drawn_model(std::uint32_t id) const {
    return actors_.drawn_model(id);
}

std::vector<std::string> PortableDrawnActors::describe_animation(std::uint32_t id) const {
    return actors_.describe_animation(id);
}

std::string PortableDrawnActors::trace_animation(std::uint32_t id) const { return actors_.trace_animation(id); }

render::HeadLook PortableDrawnActors::drawn_look(std::uint32_t id) const { return actors_.drawn_look(id); }

bool PortableDrawnActors::drawn_transform(std::uint32_t id, glm::mat4& world) const {
    return actors_.drawn_transform(id, world);
}

bool PortableDrawnActors::drawn_bone(std::uint32_t id, int bone, glm::mat4& world) const {
    return actors_.drawn_bone(id, bone, world);
}

bool PortableDrawnActors::name_position(std::uint32_t id, glm::vec3& position) const {
    return actors_.drawn_name_position(id, position);
}

bool PortableDrawnActors::rider_top(std::uint32_t id, glm::vec3& top) const { return actors_.drawn_rider_top(id, top); }

bool PortableDrawnActors::drawn(std::uint32_t id, Drawn& out) const {
    out = {actors_.drawn_mesh(id), actors_.drawn_standing(id), actors_.drawn_alpha(id), false};
    return out.mesh != nullptr;
}

bool PortableDrawnActors::bounds(std::uint32_t id, glm::vec3& center, float& radius) const {
    return actors_.spawn_bounds(id, center, radius);
}

bool PortableDrawnActors::bone(std::uint32_t id, int bone, glm::mat4& world) const {
    return actors_.drawn_bone(id, bone, world);
}

bool PortableDrawnActors::playing(std::uint32_t id, std::string_view code, float& time) const {
    return actors_.drawn_playing(id, code, time);
}

bool PortableDrawnActors::clip(std::uint32_t id, const assets::AnimationClip*& clip, float& time, bool& loop,
                                float& scale, std::optional<assets::SequenceBlend>& from) const {
    return actors_.drawn_clip(id, clip, time, loop, scale, from);
}

void collect_effect_actors(const game::WorldState& world, const DrawnActors& actors,
                           const std::function<bool(std::uint32_t id)>& in_view,
                           std::vector<ActorEmitters::Actor>& emitters, std::vector<ActorEmitters::Actor>& glows) {
    emitters.clear();
    glows.clear();
    DrawnActors::Drawn d;
    for (const auto& [id, spawn] : world.spawns) {
        if (!actors.drawn(id, d) || (d.mesh->emitters.empty() && d.mesh->glows.empty())) continue;
        ActorEmitters::Actor actor{id, d.mesh, d.standing, d.alpha, d.hands || !in_view || in_view(id),
                                   spawn.particle_radius, spawn.incarnation, d.hands};
        if (!d.mesh->emitters.empty()) emitters.push_back(actor);
        if (!d.mesh->glows.empty()) glows.push_back(actor);
    }
}

void collect_rain_bodies(const game::WorldState& world, const DrawnActors& actors, const glm::vec3& camera,
                         std::uint32_t hidden, render::RainBodies& bodies) {
    // The body's width: a share of its height (a person, their arms and what they hold), or of the sphere round the
    // whole model (a wolf, a dragon), which is generous.
    constexpr float kOfHeight = 0.3f, kOfSphere = 0.45f;
    constexpr float kReach = render::RainBodies::kReach + 20.0f; // before the bones are asked for; `add` checks again
    bodies.begin(camera);
    for (const auto& [id, spawn] : world.spawns) {
        const glm::vec3 away = (spawn.display_valid ? spawn.display_position : spawn.position) - camera;
        if (id == hidden || !(glm::dot(away, away) <= kReach * kReach)) continue;
        glm::vec3 origin, name;
        float radius = 0.0f;
        if (!actors.bounds(id, origin, radius) || !actors.name_position(id, name)) continue;
        // From where its name hangs to its feet: the origin is up to half its size above them.
        const float height = std::max(name.z - origin.z, 0.0f) + 0.5f * std::max(spawn.size, 0.0f);
        bodies.add({glm::vec3(origin.x, origin.y, name.z - height), name.z, std::max(height * kOfHeight, radius * kOfSphere)});
    }
    bodies.finish();
}

} // namespace hailstone::app
