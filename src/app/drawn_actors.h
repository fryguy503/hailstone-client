#pragma once

// What the client reads of the characters as a renderer drew them, from whichever renderer did: Vulkan's
// render::ActorRenderer or Direct3D 12's render::PortableActors. Both answer from the pose the frame drew, so an
// item's fire hangs from the same bone, a nameplate sits at the same height and the camera rides the same saddle in
// either. Client code asks this, not a renderer: it is the actors' half of one renderer-neutral interface.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "app/actor_emitters.h"
#include "app/actor_glows.h"
#include "render/actor_model.h"
#include "render/head_look.h"
#include "render/rain_bodies.h"

namespace hailstone::game { struct Spawn; struct WorldState; }
namespace hailstone::render { class ActorRenderer; class PortableActors; }

namespace hailstone::app {

class DrawnActors {
public:
    virtual ~DrawnActors() = default;
    using Model = std::shared_ptr<const assets::CharacterModel>;

    // The model a spawn's race and gender give, built now if it is not yet (mount seats, animation lengths); and
    // the same only when it is ready, asking for it otherwise (a draw's, a ring's or a nameplate's: null meanwhile).
    virtual render::ActorModelQueue::Choice choose_model(const game::Spawn& spawn) const = 0;
    virtual Model ready_model(const game::Spawn& spawn) const = 0;

    // The model a spawn was last drawn with (nullptr: not drawn), and a bone's world matrix in that pose.
    virtual const assets::CharacterModel* drawn_model(std::uint32_t id) const = 0;
    virtual bool drawn_transform(std::uint32_t id, glm::mat4& world) const = 0;
    virtual bool drawn_bone(std::uint32_t id, int bone, glm::mat4& world) const = 0;
    // Where its name hangs as drawn (the model's name bone).
    virtual bool name_position(std::uint32_t id, glm::vec3& position) const = 0;
    // A rider's head as drawn on its mount's seat (false: not riding, or not drawn).
    virtual bool rider_top(std::uint32_t id, glm::vec3& top) const = 0;

    // The actors' effects (app/actor_emitters.h, app/actor_glows.h).
    struct Drawn {
        const assets::CharacterMesh* mesh = nullptr; // the dressed mesh: its emitters and glows
        bool standing = false;                        // render::ActorRenderer::drawn_standing
        float alpha = 1.0f;
        bool hands = false; // the hidden local body in first person: its hands alone (ActorEmitters::Actor::hands_only)
    };
    // False when the spawn was not drawn with a dressed mesh.
    virtual bool drawn(std::uint32_t id, Drawn& out) const = 0;
    // Where it was last drawn: the model origin and a generous radius.
    virtual bool bounds(std::uint32_t id, glm::vec3& center, float& radius) const = 0;
    // ActorEmitters::BoneWorld (first person's hands included), ActorEmitters::Playing and ActorGlows::DrawnClip.
    virtual bool bone(std::uint32_t id, int bone, glm::mat4& world) const = 0;
    virtual bool playing(std::uint32_t id, std::string_view code, float& time) const = 0;
    virtual bool clip(std::uint32_t id, const assets::AnimationClip*& clip, float& time, bool& loop, float& scale,
                      std::optional<assets::SequenceBlend>& from) const = 0;
    // /debug_animinfo: render::describe_pose of the spawn as last drawn; empty when it was not.
    virtual std::vector<std::string> describe_animation(std::uint32_t) const { return {}; }
    // /debug_animtrace: the spawn's line as last drawn (its clips, where it stands, its heading); empty when it was not.
    virtual std::string trace_animation(std::uint32_t) const { return {}; }
    // /debug_animinfo: the head's turn the spawn was drawn with last (render/head_look.h); none when it was not.
    virtual render::HeadLook drawn_look(std::uint32_t) const { return {}; }
};

class VulkanDrawnActors final : public DrawnActors {
public:
    explicit VulkanDrawnActors(render::ActorRenderer& actors) : actors_(actors) {}
    const render::ActorRenderer* renderer() const { return &actors_; }
    render::ActorModelQueue::Choice choose_model(const game::Spawn& spawn) const override;
    Model ready_model(const game::Spawn& spawn) const override;
    const assets::CharacterModel* drawn_model(std::uint32_t id) const override;
    bool drawn_transform(std::uint32_t id, glm::mat4& world) const override;
    bool drawn_bone(std::uint32_t id, int bone, glm::mat4& world) const override;
    bool name_position(std::uint32_t id, glm::vec3& position) const override;
    bool rider_top(std::uint32_t id, glm::vec3& top) const override;
    bool drawn(std::uint32_t id, Drawn& out) const override;
    bool bounds(std::uint32_t id, glm::vec3& center, float& radius) const override;
    bool bone(std::uint32_t id, int bone, glm::mat4& world) const override;
    bool playing(std::uint32_t id, std::string_view code, float& time) const override;
    bool clip(std::uint32_t id, const assets::AnimationClip*& clip, float& time, bool& loop, float& scale,
              std::optional<assets::SequenceBlend>& from) const override;
    std::vector<std::string> describe_animation(std::uint32_t id) const override;
    std::string trace_animation(std::uint32_t id) const override;
    render::HeadLook drawn_look(std::uint32_t id) const override;

private:
    render::ActorRenderer& actors_;
};

// Direct3D 12's. It keeps no first-person hand pose: the hidden local body is not drawn, so in first person its
// items' effects do not show (docs/graphics.md "Direct3D 12").
class PortableDrawnActors final : public DrawnActors {
public:
    explicit PortableDrawnActors(render::PortableActors& actors) : actors_(actors) {}
    const render::PortableActors* renderer() const { return &actors_; }
    render::ActorModelQueue::Choice choose_model(const game::Spawn& spawn) const override;
    Model ready_model(const game::Spawn& spawn) const override;
    const assets::CharacterModel* drawn_model(std::uint32_t id) const override;
    bool drawn_transform(std::uint32_t id, glm::mat4& world) const override;
    bool drawn_bone(std::uint32_t id, int bone, glm::mat4& world) const override;
    bool name_position(std::uint32_t id, glm::vec3& position) const override;
    bool rider_top(std::uint32_t id, glm::vec3& top) const override;
    bool drawn(std::uint32_t id, Drawn& out) const override;
    bool bounds(std::uint32_t id, glm::vec3& center, float& radius) const override;
    bool bone(std::uint32_t id, int bone, glm::mat4& world) const override;
    bool playing(std::uint32_t id, std::string_view code, float& time) const override;
    bool clip(std::uint32_t id, const assets::AnimationClip*& clip, float& time, bool& loop, float& scale,
              std::optional<assets::SequenceBlend>& from) const override;
    std::vector<std::string> describe_animation(std::uint32_t id) const override;
    std::string trace_animation(std::uint32_t id) const override;
    render::HeadLook drawn_look(std::uint32_t id) const override;

private:
    render::PortableActors& actors_;
};

// This frame's actors that have emitters (`emitters`) or glows (`glows`), from the world's spawns as `actors` drew
// them; both lists are replaced. `in_view` (ActorEmitters::Actor::in_view) is asked of every one but the hands.
void collect_effect_actors(const game::WorldState& world, const DrawnActors& actors,
                           const std::function<bool(std::uint32_t id)>& in_view,
                           std::vector<ActorEmitters::Actor>& emitters, std::vector<ActorEmitters::Actor>& glows);

// The drawn characters near `camera` that the modern look's rain and snow end at; `hidden` (the player's own body in
// first person) is left out.
void collect_rain_bodies(const game::WorldState& world, const DrawnActors& actors, const glm::vec3& camera,
                         std::uint32_t hidden, render::RainBodies& bodies);

} // namespace hailstone::app
