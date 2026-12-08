#pragma once

// Spell effects an extension (core/extensions.h, docs/extensions.md) supplies: for an EQ spell's stage (its spell id,
// its effect number, the one a spell's record names, spellsnew.eff's; the stage cast or impact), effects of its own
// that run over time and give quads to draw each frame, on the caster or the struck spawn (or, the missile stage, on
// the projectile in flight), in place of the game's emitters or beside them. Not the original's.
//
// A source's functions are called on the main thread; an EffectRun's too. read_texture may be called from the particle
// renderer's loader thread.

#include <cstddef>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "assets/model.h"

namespace hailstone::game {

class ParticleSystem;
struct Particle;

// One quad: facing the camera, or (a streak layer's) running along `along` with its width facing the camera.
struct EffectQuad {
    glm::vec3 position{0.0f}; // world: its middle
    glm::vec2 size{1.0f};     // width and height, world units (a streak's height is along's length)
    glm::vec4 color{1.0f};    // 0..1
    std::uint32_t cell = 0;   // into the texture's grid, row by row
    float spin = 0.0f;        // radians, turning it on the screen (not a streak)
    glm::vec3 along{0.0f};    // a streak's direction and length: its texture runs from position - along / 2 (u 0) on
                              // to position + along / 2 (u 1)
};

// A corner of a mesh triangle.
struct EffectVertex {
    glm::vec3 position{0.0f}; // world
    glm::vec2 uv{0.0f};
    glm::vec4 color{1.0f}; // 0..1; a triangle takes its first corner's
};

// Quads, or mesh triangles, drawn with one texture the same way.
struct EffectLayer {
    std::string texture;  // a name read_texture serves
    glm::uvec2 grid{1};   // the texture's columns and rows of cells (quads only)
    bool additive = true; // else blended by alpha
    bool streak = false;  // its quads run along their `along`
    std::uint8_t wrap = 0; // triangles only: its texture repeats, 1 across and 2 up and down; 0 clamped
    std::vector<EffectQuad> quads;
    std::vector<EffectVertex> triangles; // three corners a triangle; a layer has quads or triangles, not both
};

// The spawn's spell points in the world this frame, in assets/model_points.h kSpellPointNames' order (default,
// chest, head, left and right hand, left and right foot, left and right eye, mouth); one its model lacks is nullopt.
using EffectPoints = std::array<std::optional<glm::vec3>, 10>;

class EffectRun {
public:
    virtual ~EffectRun() = default;
    // Advances `dt` s, the effect placed by `world` (its origin at the actor's feet, z up); false once it has ended
    // and shows nothing more.
    virtual bool update(float dt, const glm::mat4& world) = 0;
    // The camera it is seen from (its view matrix, the world to the eye), before update: an effect whose parts turn
    // to face it (an M2's billboard bones) uses it. Not given: they do not turn.
    virtual void set_view(const glm::mat4& view) { (void)view; }
    // The spawn's points, before update: an effect with parts at the spawn's head or hands uses them. Not given:
    // every part is at the feet.
    virtual void set_points(const EffectPoints& points) { (void)points; }
    // An effect of the spawn's own model (EffectSource::spawn_model_effect, an M2 creature's emitters), before update:
    // `bone(i, world)` gives the model's bone i as the spawn is drawn (false when it cannot), its tracks play `time` ms
    // into its sequence `sequence`, blended from `from` while the spawn blends out of another (null: none), and the
    // spawn is drawn `scale` times its model's size. update's `world` is then unused. Not given this frame: it shows
    // nothing and waits.
    using SpawnBone = std::function<bool(int bone, glm::mat4& world)>;
    virtual void set_spawn_pose(const SpawnBone& bone, std::size_t sequence, std::uint32_t time,
                                const assets::SequenceBlend* from, float scale) {
        (void)bone, (void)sequence, (void)time, (void)from, (void)scale;
    }
    // Stops it emitting (its projectile has landed): what it has made finishes, and update then ends it.
    virtual void finish() {}
    // What it shows now, into `out` (cleared first by the caller).
    virtual void layers(std::vector<EffectLayer>& out) const = 0;
};

// Missile: in flight, on the server's spell missile or Hailstone's bolt (app::SpellBolts, the viewer's); its
// effects play until finish() is called, as it lands. State (Hailstone's): on a spawn while the spell's buff or
// debuff lasts there (app::SpellParticles, of the spawns whose buffs the client knows); finish()ed as it goes.
enum class EffectStage : std::uint8_t { Cast = 0, Missile = 1, Impact = 2, State = 3 };

// An EQ spell's stage as it plays.
struct SpellStageRequest {
    std::uint32_t spell = 0;  // the EQ spell id; 0 for an effect packet's (OP_SpellEffect, the nimbus packets)
    std::uint32_t effect = 0; // its effect number (the spell's spell_anim, or the packet's); 0 when it has none
    EffectStage stage = EffectStage::Cast;
};

// An effect a source starts for a stage, and on whom: at cast, the caster; at impact, the struck spawn, or the
// caster when `on_caster`; in flight, the projectile (its origin at the projectile, x along its flight, z up).
struct StageEffect {
    std::unique_ptr<EffectRun> run;
    bool on_caster = false;
};

// A sound a source plays for a stage, and on whom (as StageEffect's): a sound file's bytes (WAV or MP3).
struct StageSound {
    std::string name; // its file, as the source names it (the decoded sound is kept by it)
    std::shared_ptr<const std::vector<std::byte>> data;
    bool on_caster = false;
};

// A sound an effect keeps playing where it is (a missile look's loop, as it flies): its own key, the sound, its place
// now.
struct PlacedStageSound {
    std::uint32_t key = 0;
    StageSound sound;
    glm::vec3 position{0.0f};
};

struct EffectSource {
    // The effects for the stage, into `out`: true when the source answers it (with none, nothing of its own plays),
    // false when the next source, then the game's emitters, answer. `replaces` (set by the source): whether the
    // game's emitters of that stage are left out.
    bool (*spell_stage)(const SpellStageRequest& request, std::vector<StageEffect>& out, bool& replaces) = nullptr;
    // A texture an effect's layers name, or nullopt. May be null.
    std::optional<std::vector<std::byte>> (*read_texture)(std::string_view name) = nullptr;
    // An effect of the model `model` (a held item's glow, assets::ItemGlow) at size `scale`, playing over and over
    // until it is dropped, or null when the source has no such model. `item_parts`: the held item's own model, of
    // which only its particles and ribbons (ItemGlow::own; its mesh is the character's). May be null.
    std::unique_ptr<EffectRun> (*model_effect)(std::string_view model, float scale, bool item_parts) = nullptr;
    // The sounds for the stage, into `out` (app::SoundEvents, as the game's stage sound would play): true when the
    // source answers it (with none, silence), false when the next source, then the game's sound, answer.
    // `replaces`: whether the game's sound of that stage is left out. May be null.
    bool (*spell_sound)(const SpellStageRequest& request, std::vector<StageSound>& out, bool& replaces) = nullptr;
    // The emitters and ribbons of a spawn's own model `model` (an M2 creature's, assets::MeshGlow::spawn_bones), `scale`
    // its units to the converted model's, running for ever on the spawn's bones (EffectRun::set_spawn_pose); null when
    // the source has no such model or it has none. May be null.
    std::unique_ptr<EffectRun> (*spawn_model_effect)(std::string_view model, float scale) = nullptr;
    // /debug_m2_spell_change: `keys` ("key = value" lines, the source's own file's) as the block for effect (else
    // spell) `number`, in place of its own, until untry_spell_blocks drops it; false with why not in `why`. May be
    // null.
    bool (*try_spell_block)(bool effect, std::int32_t number, std::string_view keys, std::string* why) = nullptr;
    // A tried block dropped (`number` 0: every one, of both kinds); whether there was one. May be null.
    bool (*untry_spell_blocks)(bool effect, std::int32_t number) = nullptr;
    // What each stage of the request's spell and effect plays, as lines for a person to read. May be null.
    std::vector<std::string> (*describe_spell)(const SpellStageRequest& request) = nullptr;
};

// Adds `source` for every later effect; false when its spell_stage is null or 8 are registered.
bool register_effect_source(const EffectSource& source);
std::size_t effect_source_count();
// For tests that add one of their own: drops those after the first `count` (nothing may ask meanwhile).
void truncate_effect_sources_for_tests(std::size_t count);

// The first source that answers the stage: its effects into `out` (cleared first), and true; false when none does.
// A source that throws is logged and skipped.
bool start_extra_spell_effect(const SpellStageRequest& request, std::vector<StageEffect>& out, bool& replaces);
// The first source that answers the stage's sound: its sounds into `out` (cleared first), and true; false when none
// does. A source that throws is logged and skipped.
bool start_extra_spell_sound(const SpellStageRequest& request, std::vector<StageSound>& out, bool& replaces);
// The first source's looping effect of the model, or null.
std::unique_ptr<EffectRun> start_extra_model_effect(std::string_view model, float scale, bool item_parts = false);
// The first source's effect of a spawn's own model (EffectSource::spawn_model_effect), or null.
std::unique_ptr<EffectRun> start_extra_spawn_model_effect(std::string_view model, float scale);
// /debug_m2_spell_change: the first source that tries spell blocks takes `keys` as effect (else spell) `number`'s;
// false with why not in `why` (none does: no source of spell looks).
bool try_extra_spell_block(bool effect, std::int32_t number, std::string_view keys, std::string* why);
// Every source drops that tried block (`number` 0: every one); whether one had it.
bool untry_extra_spell_blocks(bool effect, std::int32_t number);
// Every source's lines on what the request's spell and effect play; empty when none describes them.
std::vector<std::string> describe_extra_spell(const SpellStageRequest& request);
// The first source's texture of that name, or nullopt.
std::optional<std::vector<std::byte>> read_extra_effect_texture(std::string_view name);

// An effect's layers drawn as still emitters of one ParticleSystem (game/particles.h set_still): a definition for each
// texture, grid, blend and kind, made once; a layer's quads as camera-facing particles, a streak's as tails
// (kTailBillboard), its triangles as kTriangleBillboard particles.
class EffectStills {
public:
    // Shows `layers` as the still emitters `key`, `key` + 1 ... (at most `max_layers`), stopping those of the layers
    // shown before (`shown_before`) and not now. Returns how many keys are in use.
    std::size_t show(ParticleSystem& particles, std::uint32_t key, std::span<const EffectLayer> layers,
                     std::size_t shown_before, std::size_t max_layers);
    // Stops the keys from `key` + `from` to `key` + `shown` - 1.
    static void stop(ParticleSystem& particles, std::uint32_t key, std::size_t from, std::size_t shown);

private:
    std::unordered_map<std::string, std::size_t> definitions_;
    std::vector<Particle> quads_; // kept for its capacity
};

} // namespace hailstone::game
