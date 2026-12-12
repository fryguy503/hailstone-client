#pragma once

// A spell look's moving picture for the viewer's batch (app/model_batch.h, docs/m2-models.md "Spell images"): the
// look played as an extension plays a spell in game (game/effect_hooks.h), on two figures in a strip from the camera's
// left to its right: the caster casts (the precast kit, kPrecast seconds), the missile flies to the target (kFlight
// seconds, when the look has one), and it lands (the impact or targetimpact kit on the target, cast and casterimpact
// on the caster, and the lasting state kit on the target), kAfter seconds more. The figures are the Luclin wood elf
// woman (race 4, gender 1); the caster plays a casting clip while she casts. The batch saves its frames, and a still
// a moment after it lands.

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "assets/character.h"
#include "assets/model_points.h"
#include "game/effect_hooks.h"
#include "game/particles.h"
#include "render/actor_renderer.h"
#include "render/camera.h"
#include "render/particle_renderer.h"
#include "render/vk_context.h"

namespace hailstone { class GameDir; }

namespace hailstone::app {

class SpellStrip {
public:
    static constexpr float kPrecast = 1.0f; // seconds of casting
    static constexpr float kFlight = 0.6f;  // seconds the missile flies, when the look has one
    static constexpr float kAfter = 1.2f;   // seconds after it lands
    static constexpr float kStill = 0.35f;  // the still's moment, after it lands

    SpellStrip(render::VkContext& vk, const GameDir& game, const assets::CharacterLibrary& library,
               const std::filesystem::path& shader_dir);
    ~SpellStrip();
    SpellStrip(const SpellStrip&) = delete;
    SpellStrip& operator=(const SpellStrip&) = delete;

    // Whether the figure could be made; `why` when not.
    bool has_figure(std::string* why) const;
    // Readies spell look `visual` (spell_visuals.txt's, else the archive folder's) at its start, having played it
    // through once unseen to find what the camera must take in; false with why when it plays nothing.
    bool start(std::int32_t visual, std::string* why);
    // How long it plays, and when its still is taken, in seconds.
    float duration() const { return landing() + kAfter; }
    float still_time() const { return landing() + kStill; }
    // Plays it on to `t` seconds (not back): what each stage shows then, and the figures posed.
    void advance_to(float t);
    // The figures, posed.
    std::span<const render::ActorDraw> draws() const { return draws_; }
    // The camera, from in front and a little above, stood back until the figures and all it showed in the unseen
    // play fit a view whose half-angles have these tangents, the layers turned to face it; `far` set to see it all.
    void fit(render::FlyCamera& camera, float tan_half_x, float tan_half_y, float& far);
    // Outside a frame: shows the layers and asks for their textures, putting up those read.
    void prepare();
    void draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view);
    // Drops what start played.
    void finish();
    // Makes the particle renderer anew (its textures freed), as the batch does its actor renderer.
    void renew_renderer();

private:
    struct Run {
        std::unique_ptr<game::EffectRun> run;
        int slot = 0; // 0 the caster, 1 the missile, 2 the target
        game::EffectStage stage = game::EffectStage::Cast;
        std::uint32_t key = 0;
        std::size_t layers = 0;
        std::vector<game::EffectLayer> shown;
    };
    float landing() const { return kPrecast + (missile_ ? kFlight : 0.0f); }
    bool begin(std::int32_t visual, std::string* why); // the block tried, the cast started, at time 0
    void play(game::EffectStage stage, int slot);
    void end_stage(game::EffectStage stage);
    void pose();
    glm::mat4 world_of(int slot) const;
    game::EffectPoints points_of(int slot);
    void step(float dt);
    void collect();

    render::VkContext& vk_;
    const GameDir& game_;
    std::filesystem::path shader_dir_;
    std::shared_ptr<const assets::CharacterModel> model_;
    std::shared_ptr<const assets::CharacterMesh> mesh_;
    const assets::AnimationClip* stand_ = nullptr;
    const assets::AnimationClip* casting_ = nullptr; // the caster's while casting; null: she stands
    std::string missing_;                            // why there is no figure
    std::array<render::ActorDraw, 2> draws_{};
    assets::SpellPoints spell_points_;
    float spacing_ = 8.0f; // from the strip's middle to each figure
    float chest_ = 3.0f;   // the missile's height above the figures' feet
    game::ParticleSystem particles_;
    game::EffectStills stills_;
    std::unique_ptr<render::ParticleRenderer> renderer_;
    std::vector<Run> runs_;
    std::uint32_t next_key_ = 0;
    bool tried_ = false;
    bool missile_ = false; // the look has a missile (found as it is started)
    bool flying_ = false, landed_ = false;
    float time_ = 0.0f;
    glm::mat4 view_{1.0f};
    glm::vec3 lo_{0.0f}, hi_{0.0f}; // what the unseen play took in
};

} // namespace hailstone::app
