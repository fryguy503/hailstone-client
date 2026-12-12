#pragma once

// M2 spell looks (docs/m2-models.md "Spell effects"), for the M2 extension. In the texture pack's m2/ folder:
//   - spell_visuals.txt: [spell_visual <n>] blocks, what a look is: the models each of its kits puts at the spawn's
//     points, and the kits' sounds. Below 1,000,000,000 a number is a SpellVisual.dbc row (m2spells writes those,
//     and the pack leaves them as written); from there up it is the pack's own.
//   - eqspell_overrides.txt: [spell <n>] (an EQ spell id) and [effect <n>] (an EQ effect number, a spell's
//     spell_anim or an OP_SpellEffect / nimbus packet's) blocks: which look, or which one model, each of EQ's
//     casting, landing, flight and lasting stages gets, and changes to that look's models for that spell alone (as
//     eq_item_model_overrides.txt changes an item's look over item_visuals.txt's).
// A look below 1,000,000,000 that spell_visuals.txt does not give is read from the archive folder's tables
// (SpellDbcTables), as the reference client reads them: Spell.dbc's m_spellVisualID[0] -> SpellVisual.dbc's kits ->
// SpellVisualKit.dbc's effect slots and sound -> SpellVisualEffectName.dbc's model, SoundEntries.dbc's files, and
// SpellVisualKitModelAttach.dbc's extra models of a kit (DB/Rec/*Rec.h's layouts).

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "assets/dbc/db2_defs.h"
#include "assets/dbc/dbc.h"

namespace hailstone::assets {

class MpqArchiveSet;

// From here up a spell_visual, spell or effect number is the pack's own: never looked up in the archive folder.
inline constexpr std::int32_t kFirstPackSpellNumber = 1'000'000'000;

// When a kit plays (SpellVisual.dbc's kits): precast while casting, cast as the cast completes, impact as it lands
// (casterimpact / targetimpact on that one, else impact: Spell_C_GetAppropriateImpactKit), state while the effect
// lasts, channel while channelling, missile in flight.
enum class SpellKit : std::uint8_t { Precast, Cast, Impact, CasterImpact, TargetImpact, State, Channel, Missile };
inline constexpr std::size_t kSpellKitCount = 8;
// Where on the spawn: SpellVisualKit.dbc's effect slots in their order, then world (the spot itself, not following
// the spawn).
enum class SpellPoint : std::uint8_t {
    Head, Chest, Base, LeftHand, RightHand, Breath, LeftWeapon, RightWeapon, Special1, Special2, Special3, World
};
inline constexpr std::size_t kSpellPointCount = 12;

std::string_view spell_kit_name(SpellKit kit);
std::string_view spell_point_name(SpellPoint point);
std::optional<SpellKit> spell_kit_of(std::string_view name); // any case
std::optional<SpellPoint> spell_point_of(std::string_view name);
// A SpellVisualKitModelAttach row's M2 attachment id as a point: those AttachSelectKit (Glue/CharacterSelection)
// gives the kit's slots (20 head, 34 chest, 19 base, 21 and 22 the hands, 17 breath, 23-25 special 1-3); nullopt
// for another.
std::optional<SpellPoint> spell_point_of_attachment(std::int32_t attachment);

// A model a kit plays.
struct SpellModel {
    std::string m2model;
    float scale = 1.0f;
    SpellPoint point = SpellPoint::Base;
    glm::vec3 offset{0.0f}; // from the point: forward, left, up
    float turn = 0.0f;      // degrees about the up axis, to the left
    // Degrees its front tips up about its left axis, as a plane's nose (after its turn): 90 points its bottom
    // forward, -90 its top. A model the reference client hangs on a hand or jaw bone, which tips it as the arm or
    // head moves, may point down or up when stood at a point (docs/m2-models.md "Where the models stand").
    float pitch = 0.0f;
    std::int32_t attach = -1; // an extra model's number (<kit>_attach<n>_), -1 a point's own (<kit>_<point>_)
    std::string note;        // m2spells' comment for it ("attachment 37: no EQ point, at the feet")
};
// A sound's files, one of which plays, picked by weight.
struct SpellSoundFile {
    std::string file;
    std::int32_t weight = 1;
};
struct SpellKitLook {
    std::vector<SpellModel> models; // the points' (in SpellPoint order), then the extra ones (by number)
    std::vector<SpellSoundFile> sound;
    bool empty() const { return models.empty() && sound.empty(); }
};
struct SpellVisualLook {
    std::array<SpellKitLook, kSpellKitCount> kits;
    const SpellKitLook& kit(SpellKit k) const { return kits[static_cast<std::size_t>(k)]; }
    SpellKitLook& kit(SpellKit k) { return kits[static_cast<std::size_t>(k)]; }
    bool empty() const;
};

// spell_visuals.txt's blocks, by number (a model named none is left out). Its keys:
//   <kit>_<point>_m2model, <kit>_<point>_scale     the model at that point, and its size (default 1)
//   <kit>_<point>_pitch                            its pitch (SpellModel::pitch; default 0)
//   <kit>_attach<n>_m2model, _scale, _point, _offset, _turn, _pitch
//                                                  an extra model, numbered 0 and up within the kit
//   <kit>_sound                                    one file, or a weighted list: a.wav 50, b.wav 50
//   missile_m2model, missile_scale, missile_sound  the missile's model and sound
// A value that does not read leaves its block out; an unknown key, another kind of block, or a model's size, place
// or turn with no m2model is warned about and skipped. Each problem adds a message ("line 3: ...") to `problems`.
std::map<std::int32_t, SpellVisualLook> parse_spell_visuals(std::string_view text,
                                                            std::vector<std::string>* problems = nullptr);
// SoundEntries row `id`'s files (SoundEntriesRec: id, ..., file[10] (3-12), freq[10] (13-22), directoryBase (23)),
// each its folder and name, weighted by its freq (1 when not above 0); none for a row not there.
std::vector<SpellSoundFile> sound_entry_files(const DbcTable& sound_entries, std::int32_t id);
// A newer client's SoundKit `kit`'s files (SoundKitEntry rows, indexed by their SoundKitID: Db2NamedTable::index_by),
// each by number (fileid\<n>.ogg: they are Ogg Vorbis files), weighted by its Frequency (1 when 0).
std::vector<SpellSoundFile> sound_kit_files(const Db2NamedTable& kit_entries, std::uint32_t kit);
// A sound value ("a.wav", "a.wav 50, b.wav 50"), or nullopt when a weight does not read.
std::optional<std::vector<SpellSoundFile>> parse_spell_sound(std::string_view value);
// The file of `files` that `roll` picks, each as likely as its weight (SoundEntries' m_freq): roll % the weights'
// sum, counted through them in order. Null for none.
const SpellSoundFile* pick_spell_sound(const std::vector<SpellSoundFile>& files, std::uint32_t roll);

// Where an EQ stage's look comes from.
enum class SpellStageSource : std::uint8_t { NotGiven, None, M2Model, SpellVisual, SpellDbc };
struct SpellStageOverride {
    SpellStageSource source = SpellStageSource::NotGiven;
    std::string m2model;     // M2Model's
    std::int32_t number = 0; // SpellVisual's or SpellDbc's
    float scale = 1.0f;
    float seconds = 0.0f; // how long it emits; 0: its sequence's length, at least a second (not a missile's or state's)
    bool keepeq = false;  // EQ's own emitters of the stage play too
    std::uint32_t sequence = 0;
    glm::vec3 offset{0.0f}; // forward, left, up
    float turn = 0.0f;      // degrees about the up axis, to the left
    float pitch = 0.0f;     // degrees its front tips up, after the turn (SpellModel::pitch)
};
// EQ's stages: 0 casting (on the caster as it casts), 1 landing (as it lands), 2 flight (the server's spell
// missiles, and projectiles thrown for a look), 3 lasting (on a spawn while the spell's buff or debuff lasts there).
// Named apart from the look's kits (precast, cast, impact...), whose keys share eqspell_overrides.txt.
inline constexpr std::size_t kSpellStageCount = 4;
// One of spell_visuals.txt's keys in an eqspell_overrides.txt block, over the look the block's stages play.
struct SpellLookKey {
    std::string key, value;
    std::size_t line = 0;
};
struct SpellOverride {
    std::array<SpellStageOverride, kSpellStageCount> stages;
    std::vector<SpellLookKey> look_keys; // in the file's order
};
struct SpellOverrides {
    std::map<std::int32_t, SpellOverride> spells, effects; // [spell <n>], [effect <n>]
};
// eqspell_overrides.txt's blocks. Its keys (<stage> casting, landing, flight or lasting):
//   spell_visual = <n>, spelldbc = <n>        every stage not given its own: a look, or Spell.dbc row n's look
//   <stage>_m2model, <stage>_spell_visual, <stage>_spelldbc
//                                             what the stage plays, one of the three; m2model none: nothing
//   <stage>_scale, _seconds, _keepeq, _sequence, _offset, _turn, _pitch
//   any key of spell_visuals.txt (<kit>_...)  over the look the block's stages play, for this block alone; a
//                                             model's m2model none drops it from the look (SpellOverride::look_keys)
// A block giving a stage two of the three (or both whole-spell keys), or a value that does not read, is left out; an
// unknown key (one of the stage keys' names of before among them, saying so) or another kind of block is warned
// about and skipped.
SpellOverrides parse_eqspell_overrides(std::string_view text, std::vector<std::string>* problems = nullptr);
// `look` with `keys` (a block's look keys) over it, as a spell_visuals.txt block's keys build one; a model named
// none, or one the look lacks that the keys name no m2model for, is dropped. What does not take is named in
// `problems`.
SpellVisualLook apply_spell_look_keys(SpellVisualLook look, const std::vector<SpellLookKey>& keys,
                                      std::vector<std::string>* problems = nullptr);

// A Spell.dbc row, for m2spells.
struct SpellDbcRow {
    std::int32_t id = 0;
    std::string_view name; // the first locale column that has one
    std::array<std::int32_t, 2> visuals{}; // m_spellVisualID
};

// The archive folder's spell tables, read. When the folder has no SpellVisual.dbc, a CASC install's DB2 tables, their
// columns from `definitions` (assets/dbc/db2_defs.h; docs/m2-models.md "A CASC install"): a spell's name (SpellName)
// and look (SpellXSpellVisual), a look's kits by the event they start at (SpellVisualEvent: precast, cast, impact,
// state and channel, matched against the 3.3.5 tables' slots) and its state kit and missile model (SpellVisual,
// SpellVisualMissile), a kit's models (SpellVisualKitModelAttach, SpellVisualEffectName) by number. Not its sounds
// (docs/unknowns.md "A CASC install's creature, item and spell looks").
class SpellDbcTables {
public:
    // Reads them from `archives` (Spell.dbc, a large table, only with `spells`); a table missing or damaged is named
    // in `problems`, and what needs it is not there.
    static SpellDbcTables read(const MpqArchiveSet& archives, bool spells, std::vector<std::string>* problems = nullptr,
                               const std::filesystem::path& definitions = shipped_db2_definitions());
    // SpellVisual row `id`'s look, or nullopt when there is no such row.
    std::optional<SpellVisualLook> visual(std::int32_t id) const;
    // Spell.dbc row `spelldbc`'s m_spellVisualID[0], or 0.
    std::int32_t visual_of_spell(std::int32_t spelldbc) const;
    std::vector<SpellDbcRow> spells() const;
    std::vector<std::int32_t> visual_ids() const; // every SpellVisual row's, in order
    // The spells a player learns: those SkillLineAbility puts in a skill line of one of `categories` (SkillLine's
    // CategoryID: 7 class skills and pet abilities, 9 secondary skills such as racials and riding, 11 professions),
    // and the spells those trigger, one step on (Spell.dbc's EffectTriggerSpell, a CASC install's SpellEffect): a
    // class spell often shows its look through one it triggers (Blizzard's ticks, Arcane Missiles' missiles). A CASC
    // install's class skills leave out its Internal, Mounts and Companions lines and take in every talent's spell
    // (TraitDefinition), as most of its class abilities are talents. Read
    // from `archives` on each call, the same kind of tables as these (DBC, else DB2); empty, with why in `problems`,
    // when they are not there. Needs the tables read with `spells`.
    std::set<std::int32_t> player_spells(const MpqArchiveSet& archives, const std::vector<std::uint32_t>& categories,
                                         std::vector<std::string>* problems = nullptr,
                                         const std::filesystem::path& definitions = shipped_db2_definitions()) const;

private:
    SpellKitLook kit(std::int32_t id) const;
    std::string model_name(std::int32_t effect_name, float* scale) const;
    std::vector<SpellSoundFile> sound(std::int32_t id) const;
    SpellKitLook kit_db2(std::int32_t id) const;
    std::string model_name_db2(std::uint32_t effect_name, float* scale) const;
    std::optional<SpellVisualLook> visual_db2(std::int32_t id) const;
    std::optional<DbcTable> spells_, visuals_, kits_, effect_names_, attaches_, sounds_;
    // The DB2 tables, when SpellVisual.dbc is not there.
    std::optional<Db2NamedTable> names2_, spell_visuals2_, visuals2_, events2_, effect_names2_, attaches2_, missiles2_;
    std::multimap<std::int32_t, std::uint32_t> attaches_by_kit_;
};

// A look a Spell.dbc row uses, with the spells that use it: by name, the names most spells share first (a spell's
// ranks), each name's rows in order.
struct SpellLookEntry {
    std::int32_t visual = 0;
    SpellVisualLook look;
    std::vector<std::pair<std::string, std::vector<std::int32_t>>> spells;
};
// Every look a Spell.dbc row uses that plays something, by number.
std::vector<SpellLookEntry> spell_look_entries(const SpellDbcTables& tables);

// spell_visuals.txt's text (m2spells): its full example, then a [spell_visual <n>] block for each look a Spell.dbc
// row uses (spell_look_entries), its comment the spells that use it, and only its kits that play something.
std::string write_spell_visuals(const SpellDbcTables& tables);
std::string write_spell_visuals(const std::vector<SpellLookEntry>& entries);
// A starting eqspell_overrides.txt: its full example alone, commented out.
std::string eqspell_overrides_template();

} // namespace hailstone::assets
