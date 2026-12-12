#pragma once

// Spawn models an extension (core/extensions.h, docs/extensions.md) supplies: a character model drawn for a race,
// gender and texture in place of the game's model of that race, and new races, numbers RoF2's race table has no row
// for, that borrow an EQ race's rules (docs/m2-models.md "Creature models", "New races"). Not the original's: a stock
// client, or Hailstone without the extension, draws such a spawn as the game does (a race with no row as a human).
//
// A source's functions may be called from any thread at once (spawns are posed and dressed on workers).

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone::assets {

struct CharacterModel;

// How a look is tried on a spawn (ActorModelSource::look).
struct ActorLookTry {
    float scale = 1.0f;
    // Files for the look's three replaceable skins (the M2 extension's creature skins, textures 11 to 13), each in
    // place of the look's own; empty: the look's.
    std::array<std::string, 3> skins;
    // Its held items this many times the size its scale gives them (a race block's held_scale).
    float held_scale = 1.0f;
};

// EQ's spawn sound kinds (game::SoundKind: RaceManager_GetSoundID's 0..43, in its order), by the names a race block's
// sound keys and /debug_m2_creature_change use ("loop", "idle1", "hit1", "death" ...).
inline constexpr std::size_t kRaceSoundKinds = 44;
std::string_view race_sound_kind_name(std::size_t kind);
// The kind named `name` (any case), or nullopt.
std::optional<std::size_t> race_sound_kind(std::string_view name);

// A sound a source gives a race (ActorModelSource::sound): its file's name (the decoded sound is kept by it) and
// its bytes.
struct ActorSound {
    std::string name;
    std::shared_ptr<const std::vector<std::byte>> data;
};

struct ActorModelSource {
    // Whether the source has a look for `race` (any gender or texture). Cheap: asked for every spawn each frame
    // until the answer is cached.
    bool (*has)(std::uint32_t race) = nullptr;
    // The model for a spawn of `race`, `gender` (0 male, 1 female, 2 neutral) and body `texture`, or null: the game's
    // own model. `eq_code` is the code of the EQ model the game would draw ("WOL"): the model's root is lowered by its
    // moddat.ini ROffset, as an EQG model's (CharacterModel::root_offset_code). Its textures are read through read_file.
    std::shared_ptr<const CharacterModel> (*find)(std::uint32_t race, std::uint8_t gender, std::uint8_t texture,
                                                  std::string_view eq_code) = nullptr;
    // A file a model's materials name (a texture), or nullopt. May be null.
    std::optional<std::vector<std::byte>> (*read_file)(std::string_view name) = nullptr;
    // The EQ race whose rules a new race `race` borrows, or 0 when it gives none. May be null.
    std::uint32_t (*like)(std::uint32_t race) = nullptr;
    // A new race's name (`plural`: its plural), or empty when it gives none. May be null.
    std::string (*race_name)(std::uint32_t race, bool plural) = nullptr;
    // A model of the source's own look number (the M2 extension's: a CreatureDisplayInfo row) as `how` tries it (its
    // scale and skins), for a spawn of `race` (the source's animation choices for it, if any) and EQ model `eq_code`,
    // whatever its races give: for trying a look on a spawn in game (/debug_m2_creature_change). Null when there is
    // none; `why` says why. May be null.
    std::shared_ptr<const CharacterModel> (*look)(std::int32_t look, const ActorLookTry& how, std::uint32_t race,
                                                  std::string_view eq_code, std::string* why) = nullptr;
    // Which of EQ's spawn sound kinds (RaceManager_GetSoundID's 0..43, game::SoundKind) race `race` has sounds of its
    // own for, a bit each (bit k: kind k), in place of its EQ race's; 0: none. May be null.
    std::uint64_t (*sound_kinds)(std::uint32_t race) = nullptr;
    // One of race `race`'s sounds of `kind`, picked by `roll` among its files by weight; nullopt when the kind is
    // silent or its file does not read. May be null.
    std::optional<ActorSound> (*sound)(std::uint32_t race, std::uint8_t kind, std::uint32_t roll) = nullptr;
    // The sounds of the source's look number `look` (the M2 extension's: a CreatureDisplayInfo row's creature sounds),
    // by EQ kind, as a race block's `sounds = creature` would give them: each kind's file names (none: EQ's would
    // play). For trying sounds in game (/debug_m2_creature_change sounds). May be null.
    std::array<std::vector<std::string>, kRaceSoundKinds> (*look_sound_files)(std::int32_t look) = nullptr;
    // One of those of `kind`, picked by `roll` by weight: its name and bytes; nullopt for none. May be null.
    std::optional<ActorSound> (*look_sound)(std::int32_t look, std::uint8_t kind, std::uint32_t roll) = nullptr;
};

// Adds `source` for every later lookup; false when has or find is null, or 8 are registered.
bool register_actor_model_source(const ActorModelSource& source);
std::size_t actor_model_source_count();
// For tests that add one of their own: drops those after the first `count` (nothing may look meanwhile).
void truncate_actor_model_sources_for_tests(std::size_t count);

// Whether a source has a look for `race`.
bool has_extra_actor_model(std::uint32_t race);
// The first source's model, or null. A source that throws is logged and skipped.
std::shared_ptr<const CharacterModel> find_extra_actor_model(std::uint32_t race, std::uint8_t gender,
                                                             std::uint8_t texture, std::string_view eq_code);
// The first source's file of that name, or nullopt.
std::optional<std::vector<std::byte>> read_extra_actor_file(std::string_view name);
// The first source's race `race` borrows, or 0.
std::uint32_t extra_race_like(std::uint32_t race);
// The first source's name for `race`, or empty.
std::string extra_race_name(std::uint32_t race, bool plural = false);
// The first source's sound kinds of `race` (ActorModelSource::sound_kinds), or 0.
std::uint64_t extra_race_sound_kinds(std::uint32_t race);
// The first source with sound kinds for `race`: its sound of `kind` (ActorModelSource::sound), or nullopt.
std::optional<ActorSound> find_extra_race_sound(std::uint32_t race, std::uint8_t kind, std::uint32_t roll);
// The first source's sounds of look `look` by kind (ActorModelSource::look_sound_files), or all empty.
std::array<std::vector<std::string>, kRaceSoundKinds> extra_look_sound_files(std::int32_t look);
// The first source's sound of look `look` and `kind` (ActorModelSource::look_sound), or nullopt.
std::optional<ActorSound> find_extra_look_sound(std::int32_t look, std::uint8_t kind, std::uint32_t roll);
// The first source's model of look `look` (ActorModelSource::look), or null with the reason in `why` (the last
// source's, or that no source gives looks).
std::shared_ptr<const CharacterModel> find_extra_actor_look(std::int32_t look, const ActorLookTry& how,
                                                            std::uint32_t race, std::string_view eq_code,
                                                            std::string* why = nullptr);

} // namespace hailstone::assets
