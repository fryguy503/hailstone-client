#pragma once

// M2 spell effects (docs/m2-models.md "Spell effects"), for the M2 extension: M2 models played as an EQ spell's cast or
// impact stage (game/effect_hooks.h), each at a point of the spawn (assets::SpellPoint), as its sequence plays: its
// animated mesh, its particle emitters and its ribbons.
//
// The texture pack's m2/eqspell_overrides.txt gives a stage its look: one model, or a look (assets/m2/m2_spells.h) of
// m2/spell_visuals.txt or of the archive folder's spell tables, directly or through a Spell.dbc row, with the block's
// changes to that look's models (assets::apply_spell_look_keys). The cast stage
// plays the look's precast kit on the caster; the impact stage its targetimpact kit (else impact) on the struck spawn,
// and its cast and casterimpact kits on the caster; its missile kit on what the spell throws; the kits' sounds with
// them (m2_spell_sound); its state kit on a spawn while the buff lasts. Its channel kit is never played: EQ has no
// channelled spells. Its models and textures are read as a zone's models' are: the archive folder, else a file of
// that name in m2/.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "assets/m2/m2.h"
#include "game/effect_hooks.h"

namespace hailstone::game {

// A run of `model` scaled by `scale`, playing its sequence `sequence` (its first when it has no such one): its mesh
// (with `skin`; none without), posed and drawn as its batches' animated colours, transparencies and texture
// coordinates say, while it emits, and its particle emitters and ribbons, emitting for `seconds` (0: the sequence's
// length, at least a second; below 0: for ever, the sequence looping, as an item's glow). Additive batches, emitters
// and ribbons (blends 3 and 4) are drawn added, the others but the modulating ones (5 and 6, not drawn) blended by
// alpha; particle heads face the camera, tails are streaks back along the particle's velocity. `item_parts`: a held
// item's own model, of which only the emitters and ribbons are drawn (its mesh, moving parts and all, is posed with
// the character: assets::ExtraItemModel::bones). Null for a model with nothing to draw.
std::unique_ptr<EffectRun> make_m2_effect(std::shared_ptr<const assets::M2Model> model,
                                          std::shared_ptr<const assets::M2Skin> skin, float scale, float seconds,
                                          bool item_parts = false, std::size_t sequence = 0);

// A spawn's own model's run (m2_spawn_model_effect): `model`'s emitters and ribbons, `scale` its units to the converted
// model's, each on its bone as EffectRun::set_spawn_pose gives it, for ever; its mesh is not drawn. Null for a model
// with neither.
std::unique_ptr<EffectRun> make_m2_spawn_effect(std::shared_ptr<const assets::M2Model> model, float scale);

// The effect source (game/effect_hooks.h): the stage's look from the pack's m2/eqspell_overrides.txt ([spell] block,
// else [effect] block), read once for each pack, with its models; its textures. False (the game's emitters play)
// when neither block gives the stage, its look has no model for it, or its look or models do not read (logged).
// The missile stage's run plays until finish().
bool m2_spell_effect(const SpellStageRequest& request, std::vector<StageEffect>& out, bool& replaces);
// The sound source (game/effect_hooks.h EffectSource::spell_sound): the stage's look's kit sounds (cast: precast on
// the caster; impact: the target's impact kit on it, cast and casterimpact on the caster; missile: its loop on the
// missile), one file of each picked by
// weight, read once for each pack from the archive folder, else m2/. False (the game's sound plays) when no block
// gives the stage, it plays one model, or its look has no sound for it; m2model none: silence.
bool m2_spell_sound(const SpellStageRequest& request, std::vector<StageSound>& out, bool& replaces);
std::optional<std::vector<std::byte>> m2_effect_texture(std::string_view name);
// The looping effect source (EffectSource::model_effect): `model` read as a stage's is (the archive folder, else
// m2/; an .mdx or .mdl name as the .m2), playing for ever; null when it does not read or has nothing to draw.
// `item_parts`: a held item's own model's particles and ribbons (make_m2_effect).
std::unique_ptr<EffectRun> m2_model_effect(std::string_view model, float scale, bool item_parts);
// The spawn's own model effect source (EffectSource::spawn_model_effect): `model`'s emitters and ribbons (read as
// m2_model_effect's, with every sequence's .anim), each on its bone as the spawn is drawn and its tracks on the M2
// sequence and time EffectRun::set_spawn_pose gives; null when it does not read or has neither.
std::unique_ptr<EffectRun> m2_spawn_model_effect(std::string_view model, float scale);

// /debug_m2_spell_change (EffectSource::try_spell_block): `keys` ("key = value" lines) read as an [effect n] (else
// [spell n]) block of eqspell_overrides.txt, which then takes the place of the file's block of that kind and number
// until the zone changes (m2_untry_spell_blocks) or the pack is set again. False, with each problem in `why`, when it
// does not read or gives no stage.
bool m2_try_spell_block(bool effect, std::int32_t number, std::string_view keys, std::string* why);
// That tried block dropped (`number` 0: every tried block, of both kinds); whether there was one.
bool m2_untry_spell_blocks(bool effect, std::int32_t number);
// Each stage of `request`'s spell and effect (its stage not used), a line each: which block gives it, its look, the
// kits that look plays at the stage with their models and sounds, what does not read, and why a look is not found.
std::vector<std::string> m2_describe_spell(const SpellStageRequest& request);

// Registers the effect source; once, any number of calls. False when the list was full.
bool register_m2_effects();

} // namespace hailstone::game
