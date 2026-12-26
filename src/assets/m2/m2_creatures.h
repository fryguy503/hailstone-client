#pragma once

// Creature models (docs/m2-models.md "Creature models", docs/research/m2-characters.md), for the M2 extension: a
// spawn's race drawn as an M2 creature of the archive folder, and new races. The texture pack's
// m2/eq_race_model_overrides.txt (assets/m2/override_text.h), a [race <n>] block a race:
//   creaturedisplay = <n>       the look of CreatureDisplayInfo row n: its model, skins, geosets and scale
//   texture<t> = <n>            the look for EQ body texture t (0 to 254), in place of creaturedisplay's
//   scale = <factor>            over the size worked out (below); 1 when not given
//   skin1, skin2, skin3 = <file>
//                               the file for creature skin 1 to 3 (replaceable textures 11 to 13), in place of the
//                               row's (a row whose skins its own client composes names none)
//   <tag or code> = <name> [v]  which AnimationData animation (and which of its variations, 0 when not given) plays
//                               for EQ's animation of that tag (STND, WALK, SLPR ...) or classic code (P01, L01,
//                               C05 ...), in place of the default (kCreatureAnimations)
//   grip_right, grip_left, grip_shield = <turn> <tilt> <roll> [<x> <y> <z>]
//                               how an EQ item sits in the right hand, the left, or as a shield (CreatureGrip); grip
//                               sets the three, a point's own key wins over it
//   like = <race>               a new race (one RoF2's race table has no row for): the EQ race whose rules it takes
//   name, name_plural = <text>  a new race's name, where the game's strings name none
// The models are converted into the character models EQG models are (assets/character.h): every rule of a spawn's
// model (EQ's animation choice, posing, culling, held items, spell points, the nameplate) works on them unchanged.
// The files are read again each time the pack is set; each model is made once for it.

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <string_view>
#include <vector>

#include "assets/actor_model_hooks.h"
#include "assets/character.h"
#include "assets/dbc/db2_defs.h"
#include "assets/dbc/dbc.h"
#include "assets/m2/m2.h"
#include "assets/m2/m2_spells.h"

namespace hailstone::assets {

class MpqArchiveSet;

// A CreatureDisplayInfo row, resolved (CCharacterComponent::ReplaceMonsterSkin @0x004F20C0, ApplyMonsterGeosets
// @0x004E7790).
struct CreatureLook {
    std::int32_t display = 0;
    std::string model;                // the .m2, as m2_file_name gives it ("Creature\\Wolf\\Wolf.m2")
    std::array<std::string, 3> skins; // replaceable textures 11, 12 and 13: files in the model's folder, or empty
    std::uint32_t geosets = 0;        // four bits a geoset group, 100s to 800s (a 3.3.5 row's; 0: every variant)
    // A newer client's row (CreatureDisplayInfoGeosetData): the geoset variants it picks, sorted (geoset_ids_of); its
    // model's other grouped parts are hidden. Empty: `geosets` says.
    std::vector<std::uint16_t> geoset_ids;
    float scale = 1.0f;               // the row's scale times its model's (CreatureModelData)
    std::int32_t sound_data = 0;      // its CreatureSoundData row: its own SoundID, else its model's; 0 none
    // Its CreatureDisplayInfoExtra row (ExtendedDisplayInfoID; 0 none): an NPC of a player race, whose face, hair and
    // gear that table gives. Its model alone is a bare character model (a retail one draws as no more than its eyes'
    // glow), so the lists of creatures leave such rows out (character_npc).
    std::int32_t extended = 0;
};

// A newer client's geoset choices for a row, CreatureDisplayInfoGeosetData's (index, value) pairs, as the geosets they
// show: (index + 1) x 100 + value, sorted, each once (index 0 value 3: 103). The groups a row names no pair for are
// hidden: a retail model's rows pick their pieces so (of fileid\1339502.m2's 159 rows all name 1xx, its legs, 110 name
// 2xx and 97 name 3xx, its shoulder pads), value 1 is named as often as any, and no pair names 0 (docs/unknowns.md).
std::vector<std::uint16_t> geoset_ids_of(std::span<const std::pair<std::uint32_t, std::uint32_t>> pairs);

// Whether a row is a player race's NPC, not a creature: it names a CreatureDisplayInfoExtra row, or its model is a
// player race's (Character\...: a folder of a 3.3.5 archive; a CASC install names its models by number, so the
// row's ExtendedDisplayInfoID is what tells them there).
bool character_npc(const CreatureLook& look);

// `rows` without a player race's NPCs, nor, for a model named by number, any other row of a model one of them draws
// (any case): a CASC install has rows of a player race's model that name no CreatureDisplayInfoExtra row (302, 3319,
// 23886 on fileid\1000764.m2), drawn bare as its eyes' glow, and no file name to tell such a model by. A named model
// keeps its other rows: its folder tells (Mists of Pandaria's Creature\LilliansSoul has one row dressed, one not).
std::vector<CreatureLook> without_character_npcs(std::vector<CreatureLook> rows);

// A CreatureSoundData row's sounds that an EQ kind can take (CreatureSoundDataRec), each a list of files by weight;
// its five fidgets as one list.
struct CreatureSounds {
    std::int32_t id = 0;
    std::vector<SpellSoundFile> exertion, exertion_critical, injury, injury_critical, death, stand, fidget, loop,
        jump_start;
};
// Each EQ kind's sounds from a creature's (empty: the creature has none of that kind). Hailstone's choice, not a
// client's rule (docs/m2-models.md "Creature sounds"): loop <- the loop; idle1 <- stand (else a fidget), idle2 <- the
// fidgets (else stand); jump <- jump start; hit1 to hit4 <- injury; gasp1 and gasp2 <- critical injury (else
// injury); death <- death; attack1 and attack2 <- exertion, attack3 <- critical exertion (else exertion). Steps,
// swimming, weapon swings and the rest have none.
std::array<std::vector<SpellSoundFile>, kRaceSoundKinds> eq_kind_sounds(const CreatureSounds& sounds);
struct EqRaceModelOverride;
// A race's sounds by EQ kind as its block gives them: nullopt plays EQ's own, an empty list nothing. With `sounds =
// creature` and the creature's sounds (`creature`), every kind takes the creature's, and a kind it has none of is
// silent: a creature was never made to sound as an EQ race does. Without them, every kind is EQ's. Then the block's
// own keys over that: sound_<kind> = <files>, none (silent) or eq (EQ's own).
std::array<std::optional<std::vector<SpellSoundFile>>, kRaceSoundKinds>
race_sound_table(const EqRaceModelOverride& block, const std::optional<CreatureSounds>& creature);

// An AnimationData row: what an M2 sequence's id names.
struct AnimationRow {
    std::uint32_t id = 0;
    std::string name;
    std::uint32_t flags = 0; // 0x10, 0x20: a fallback reached through the row plays backwards, or held
    std::uint32_t fallback = 0;
};

class AnimationTable {
public:
    static AnimationTable from(const DbcTable& table);
    void add(AnimationRow row);
    const AnimationRow* row(std::uint32_t id) const;
    // The id of the row named `name` (any case), or nullopt.
    std::optional<std::uint32_t> id_of(std::string_view name) const;
    std::size_t size() const { return rows_.size(); }

private:
    std::map<std::uint32_t, AnimationRow> rows_;
    std::map<std::string, std::uint32_t, std::less<>> by_name_; // lower case
};

// The archive folder's creature tables (DBFilesClient\CreatureDisplayInfo, CreatureModelData, AnimationData). When
// the folder has no CreatureDisplayInfo.dbc or CreatureModelData.dbc, the two are a CASC install's DB2 tables, their
// columns from `definitions` (assets/dbc/db2_defs.h; docs/m2-models.md "A CASC install"): a row's model and skins
// by number (fileid\<n>.m2, fileid\<n>.blp), its scale; not its geosets (docs/unknowns.md). AnimationData is the
// archive folder's alone: a DB2 one has no names, and EQ's animations are found by name.
class CreatureDbcTables {
public:
    // Reads them from `archives`; a table missing or damaged is named in `problems`, and what needs it is not there.
    static CreatureDbcTables read(const MpqArchiveSet& archives, std::vector<std::string>* problems = nullptr,
                                  const std::filesystem::path& definitions = shipped_db2_definitions());
    static CreatureDbcTables from(std::optional<DbcTable> displays, std::optional<DbcTable> models,
                                  std::optional<DbcTable> animations);
    // Row `display`'s look, or nullopt when there is no such row or its model is missing.
    std::optional<CreatureLook> look(std::int32_t display) const;
    // Every row's look that has a model, by id.
    std::vector<CreatureLook> looks() const;
    const AnimationTable& animations() const { return animations_; }
    // CreatureSoundData row `id`'s sounds (a look's sound_data), or nullopt when it is not there: the archive
    // folder's CreatureSoundData.dbc and SoundEntries.dbc, else with the DB2 pair the install's CreatureSoundData and
    // SoundKitEntry (files by number).
    std::optional<CreatureSounds> sounds(std::int32_t id) const;
    // Sets the sound tables (tests; read() reads them).
    void set_sound_tables(std::optional<DbcTable> sound_data, std::optional<DbcTable> sound_entries) {
        sound_data_ = std::move(sound_data);
        sound_entries_ = std::move(sound_entries);
    }

private:
    std::optional<CreatureLook> look_db2(std::int32_t display) const;
    std::optional<DbcTable> sound_data_, sound_entries_;          // CreatureSoundData, SoundEntries
    std::optional<Db2NamedTable> sound_data2_, sound_kit_entries2_; // their DB2 ones, with the DB2 pair
    std::optional<DbcTable> displays_, models_;
    // A pack's cache's CreatureDisplayInfoGeosetData.dbc (m2cache writes it for a CASC install's rows; a 3.3.5
    // folder has none): each display's (geoset index, value) pairs, as the DB2 table's.
    std::map<std::int32_t, std::vector<std::pair<std::uint32_t, std::uint32_t>>> dbc_geosets_;
    std::optional<Db2NamedTable> displays2_, models2_; // the DB2 pair, when the DBC pair is not there
    // A newer client's rows' geosets (CreatureDisplayInfoGeosetData: display, geoset index, value), with the DB2
    // pair; indexed by display.
    std::optional<Db2NamedTable> geosets2_;
    AnimationTable animations_;
};

// Which sequence plays for an animation (CM2Model::SequenceFallbackById @0x00826350): the model's sequence of that
// id, else the first its AnimationData fallbacks reach (a walk bounded by the table), else Stand, else Closed, else the
// model's first. `mode` is the walk's: 0 forward, 1 backwards (a row of flag 0x10 passed an odd number of times),
// 2 and 3 a row of flag 0x20 passed (played forward here: docs/unknowns.md). nullopt for a model with no sequence.
struct SequenceChoice {
    std::size_t index = 0; // into M2Model::sequences
    std::uint32_t id = 0;
    int mode = 0;
    bool fell_back = false;   // not the id asked for
    bool last_resort = false; // the walk ended without one: Stand, Closed or the first
};
std::optional<SequenceChoice> m2_choose_sequence(const M2Model& model, std::uint32_t id, std::uint16_t variation,
                                                 const AnimationTable& animations);

// Whether AnimationData id `id` is a walk, run, swim or other locomotion (IsLocomotionAnimId @0x00714E80): its
// sequence's move speed sets its rate in the reference client (CGUnit_C::PlayBaseAnimation), and a converted clip
// of it keeps the speed (AnimationClip::move_speed).
bool m2_locomotion_animation(std::uint32_t id);

// The default animation of each EQ animation tag (game/mechanics/anim_select.h's sequence table): an AnimationData
// name. A tag not listed takes EQ's own fallback (STND at last).
struct CreatureAnimation {
    std::string_view tag;  // "STND"
    std::string_view name; // "Stand"
};
std::span<const CreatureAnimation> creature_animations();

// A pack's choice of animation for an EQ tag: an AnimationData name, or its id (`id`, then `name` is the id as text:
// for a newer client's table, which has no names), and its variation; then perhaps more to try in order (`then`):
// the first the model has a sequence of plays, else the first's AnimationData fallbacks.
struct AnimationChoice {
    std::string name;
    std::uint16_t variation = 0;
    std::optional<std::uint32_t> id;
    std::vector<AnimationChoice> then;
};
// An animation key's value: "<name or id> [variation]" ("Stand", "Stand 2", "0", "0 2"), or a comma-separated list of
// them tried left to right ("0, 12345, Stand 2"); nullopt (with `why`) when an entry does not read.
std::optional<AnimationChoice> parse_animation_choice(std::string_view value, std::string* why = nullptr);

// m2/eq_race_model_mappings.txt (docs/m2-models.md "Animation mappings"): which animation each EQ tag plays for every
// creature of the pack, under a race block's own keys and over the names of creature_animations():
//   [m2 animation mapping]
//   # Stand
//   STND = 0          an EQ tag (or a classic code) = an AnimationData id, or a name, and perhaps a variation
// A pack whose archive folder has no AnimationData names (a CASC install's table has none) plays its creatures by
// it. Each problem adds a message ("line 3: ...") to `problems`; a line that does not read is skipped.
std::map<std::string, AnimationChoice, std::less<>> parse_eq_animation_mappings(
    std::string_view text, std::vector<std::string>* problems = nullptr);
// The file m2races writes: the header, then each tag of creature_animations() with its name as a comment and its id in
// `animations` (a name the table lacks: the line commented out).
std::string write_eq_animation_mappings(const AnimationTable& animations);

// M2 units are about a third of EQ's (an M2 human some 2 tall, an EQ one 6): a converted model is made this many
// times its size before its rows' and the pack's scales (docs/unknowns.md until checked against EQ's models).
inline constexpr float kM2ToEqScale = 3.0f;

// How an EQ item sits at one of a creature's hand points (a [race n] block's grip keys): assets::HandGrip, its points
// kGripRight, kGripLeft and kGripShield.
using CreatureGrip = HandGrip;

// How a model is converted.
struct CreatureConversion {
    // The model's code: a name no EQ model has, and the key its dressed meshes are cached by
    // (CharacterLibrary::dress), so a model of another size needs another (creature_code).
    std::string code;
    float scale = 1.0f;      // applied to every position (kM2ToEqScale x the look's x the pack's)
    float held_scale = 1.0f; // applied to EQ's items it holds (the look's x the block's scale x its held_scale)
    std::uint32_t geosets = 0;
    std::vector<std::uint16_t> geoset_ids; // CreatureLook::geoset_ids: when not empty, the only grouped parts shown
    std::array<std::string, 3> skins; // replaceable textures 11, 12, 13
    // The pack's choices over creature_animations(), by tag (upper case).
    std::map<std::string, AnimationChoice, std::less<>> animations;
    // How EQ's items sit at the hand points (kGripRight, kGripLeft, kGripShield).
    std::array<CreatureGrip, 3> grips{};
    // The .m2 file (look's model): its particle emitters and ribbons run on the spawn's bones as a glow of the model
    // (MeshGlow::spawn_bones). Empty: they are not run.
    std::string file;
    // A sequence kept in an .anim file: its bytes, or nullopt (the sequence is left out). May be empty: none read.
    std::function<std::optional<std::vector<std::byte>>(const M2Sequence&)> read_anim;
};

// The code of CreatureDisplayInfo row `display`'s model at a race block's `scale`, `grips` and `skins`: "M2C1234",
// "M2C1234S0.5" at a scale other than 1, "G" and a number for grips other than none, and "K" and a number for skins
// given (the same skins the same number on every run), and "H" and the factor for a held_scale other than 1.
std::string creature_code(std::int32_t display, float scale, const std::array<CreatureGrip, 3>& grips = {},
                          const std::array<std::string, 3>& skins = {}, float held_scale = 1.0f);

// `model` with `skin` as a character model (docs/research/m2-characters.md "Where it lives in the code"): vertices in
// bind space with up to four weights, each bone posed about its pivot (an M2 bone's T(pivot + t) R S T(-pivot) is the
// pose translation pivot + t - R(S pivot), so the inverse binds are the identity), clips named "<tag>_BA_1" with EQ's
// classic codes as aliases (eqg_character::classic_aliases) and each its M2 sequence (AnimationClip::source_sequence),
// its emitters and ribbons as a glow of the model when `how.file` names it, and still bones at the attachments EQ
// looks for: ARMR_WEAP (1), ARML_WEAP (2), ARML_SHLD (0), each turned and moved by its grip (how.grips), HEAD_NAME
// (18, the nameplate), and the spell points (20 head, 34 chest, 19 base, 21 and 22 the hands, 17 the mouth). Bones on
// global sequences and billboards are its live bones (m2_creature_compose). A walk's or run's clip keeps its move
// speed (AnimationClip::move_speed). Throws std::runtime_error with the reason when nothing of it can be drawn.
// `notes` gets what was left out.
CharacterModel m2_creature_model(M2Model model, const M2Skin& skin, const AnimationTable& animations,
                                 const CreatureConversion& how, std::vector<std::string>* notes = nullptr);

// Head tracking's neck and head of an M2 skeleton (CharacterModel::key_neck, key_head; render/head_look.h), from its
// key bones: the head is key bone 6 (the wowdev wiki's M2 key-bone list, checked against real files: it sits at
// the front of the head, the jaw's key bone 7 under it), the neck its parent. False with no head, or when the head
// sits on the body, as a WLD head on the chest does not turn: its parent is a root, is the root, lower spine or
// waist (key bones 26, 4, 5), or hangs from one of them or from a root (a spider's head on its body, a murloc's on
// its chest).
bool m2_head_look_bones(const M2Model& model, std::int32_t& neck, std::int32_t& head);

// A converted model's pose (CharacterModel::live_bones): `local`, a clip's poses, with each bone on a global
// sequence taking that loop's values at `global_ms` (the scene's clock, as CM2Model keeps global sequences), composed
// into model-space `world` with each billboard turned to `view` (m2_camera_frame of the camera and the actor's
// placement; null: not turned), its children with it. A model without live bones poses as CharacterModel::compose.
void m2_creature_compose(const CharacterModel& model, std::span<BonePose> local, std::uint32_t global_ms,
                         const glm::mat3* view, std::vector<glm::mat4>& world);

// A [race <n>] block of eq_race_model_overrides.txt.
struct EqRaceModelOverride {
    std::uint32_t race = 0;
    std::int32_t creaturedisplay = 0; // 0: none
    std::map<std::uint8_t, std::int32_t> textures; // EQ body texture -> CreatureDisplayInfo row
    float scale = 1.0f;
    // held_scale: EQ's items in its hands this many times the size its scale gives them (CharacterModel::held_scale),
    // for a model whose hands are out of proportion to EQ's items.
    float held_scale = 1.0f;
    std::array<std::string, 3> skins; // skin1 to skin3: files over the row's creature skins; empty: the row's
    std::map<std::string, AnimationChoice, std::less<>> animations; // by tag, upper case
    std::array<CreatureGrip, 3> grips{};                            // kGripRight, kGripLeft, kGripShield
    std::uint32_t like = 0; // 0: none
    std::string name, name_plural;
    // sounds = creature: its row's creature sounds (eq_kind_sounds) in place of EQ's for the kinds they give.
    bool creature_sounds = false;
    // sound_<kind> = <file> [weight], ...: a kind's files over any other (empty: none: that kind is silent).
    std::map<std::size_t, std::vector<SpellSoundFile>> sounds;
    // sound_<kind> = eq: that kind is EQ's own, whatever the creature's.
    std::set<std::size_t> eq_sounds;
};
// The [race <n>] blocks of an eq_race_model_overrides.txt. Each problem adds a message ("line 3: ...") to `problems`;
// a key whose value does not read is skipped, and an unknown key or another kind of block is warned about and
// skipped. A block with neither a look nor `like` is left out.
std::vector<EqRaceModelOverride> parse_eq_race_model_overrides(std::string_view text,
                                                               std::vector<std::string>* problems = nullptr);
// A starting eq_race_model_overrides.txt (m2races writes it when the pack has none): its keys, explained, and an
// example, commented out.
std::string eq_race_model_overrides_template();

// The actor model source (assets/actor_model_hooks.h) for the pack in use.
bool m2_has_race_model(std::uint32_t race);
std::shared_ptr<const CharacterModel> m2_race_model(std::uint32_t race, std::uint8_t gender, std::uint8_t texture,
                                                    std::string_view eq_code);
std::optional<std::vector<std::byte>> m2_race_file(std::string_view name);
std::uint32_t m2_race_like(std::uint32_t race);
std::string m2_race_name(std::uint32_t race, bool plural);
// CreatureDisplayInfo row `display` at `how`'s scale and with its skins (in place of the block's), for a spawn of
// `race` and EQ model `eq_code`, whatever the pack's blocks give: ActorModelSource::look, for
// /debug_m2_creature_change. Null with the reason in `why`.
std::shared_ptr<const CharacterModel> m2_creature_look(std::int32_t display, const ActorLookTry& how,
                                                       std::uint32_t race, std::string_view eq_code, std::string* why);
// ActorModelSource::sound_kinds and sound: a race's block's sounds (sounds = creature, sound_<kind>), each kind's
// files read once for the pack from the archive folder, else m2/.
std::uint64_t m2_race_sound_kinds(std::uint32_t race);
std::optional<ActorSound> m2_race_sound(std::uint32_t race, std::uint8_t kind, std::uint32_t roll);
// ActorModelSource::look_sound_files and look_sound: CreatureDisplayInfo row `look`'s creature sounds by EQ kind
// (eq_kind_sounds), whatever the race blocks give.
std::array<std::vector<std::string>, kRaceSoundKinds> m2_look_sound_files(std::int32_t look);
std::optional<ActorSound> m2_look_sound(std::int32_t look, std::uint8_t kind, std::uint32_t roll);

// Registers the actor model source; once, any number of calls. False when the list was full.
bool register_m2_creatures();

} // namespace hailstone::assets
