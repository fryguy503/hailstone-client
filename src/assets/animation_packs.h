#pragma once

// Animation packs: a model's clips read from a binary glTF 2.0 file of the player's own
// (docs/research/animation-packs.md). One file per model, named by its code (`DAM.glb`), each glTF animation a clip.
// An installed add-on's may be sealed instead (`DAM.hsglb`, core/pack_seal.h): read the same, once opened with the
// pack's key. A plain file beside a sealed one wins.
//
// The file's joints are matched to the model's bones by name and calibrated against the model's rest pose in model
// space, so the file's axes (Y up), bone rolls and rest pose need not be EQ's: each frame, a bone's model-space
// rotation is the file joint's times a fixed per-bone offset taken at rest. Bone lengths stay the model's; the root
// and the hip bone (the root's child) take the file's model-space motion from its rest pose. Scale channels are
// ignored. Every channel is sampled onto one even grid, the clip's smallest key interval in whole milliseconds.

#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "assets/character.h"
#include "core/pack_seal.h"

namespace hailstone::assets {

struct PackClips {
    // Animation name (the part after Blender's last '|') -> clip, its tracks in `model`'s bone order.
    std::map<std::string, AnimationClip, std::less<>> clips;
    std::vector<std::string> log; // what was skipped and why (an unknown joint, an unreadable animation, ...)
    // Detail for --verbose (log::debug): the animations no rule names, in one line. A pack's file often keeps
    // alternatives its manifest does not pick, so they stay out of the normal log.
    std::vector<std::string> debug_log;
    bool refused = false;         // the whole file: it does not parse, is for another skeleton, or is not finite
    // Refused because a bone of the model has no joint in the file: it was made for another skeleton (the Luclin wood
    // elf's ELM.glb met by a classic model that borrows ELM's clips). Normal while Luclin models are switched off
    // per race, so nothing is logged.
    bool other_skeleton = false;
};

// A clip code as an animation name: a letter, two digits, an optional take letter, then optionally a weapon style
// ("L01", "C01B", "L01_2H").
bool pack_clip_code_name(std::string_view name);

// Reads `glb` for `model`. An animation is read when its name is a clip code or `wanted` says so (a manifest's
// rules name it); any other is skipped and logged. `file_code`: the model the file was made for, when it is another
// (a donor's file, ELM.glb, read for the Dark Elf): joint names starting with it are read with `model`'s code.
// The file must name every bone of `model`, or it is refused (other_skeleton).
PackClips read_pack_clips(std::span<const std::byte> glb, const CharacterModel& model,
                          const std::function<bool(std::string_view)>& wanted = {}, std::string_view file_code = {});

// hailstone.ini display.animation_packs: pack folder names under `packs` (the data folder's animations/) or absolute
// paths, comma-separated, first first; "off" or empty: none.
std::vector<std::filesystem::path> animation_pack_setting(std::string_view value, const std::filesystem::path& packs);

// The Options window's animation pack choice, one pack (as its texture pack choice): "Off", then the folders of
// `packs` (animation_pack_names, sorted). animation_pack_choice reads display.animation_packs as an index of that
// list: 0 for none, -1 for what one entry cannot show (several packs, a path, a folder that is gone), which the
// window leaves as it is until another choice is made. animation_pack_value is the setting for a choice ("off", or
// the folder's name), nullopt out of range.
std::vector<std::string> animation_pack_names(const std::filesystem::path& packs);
int animation_pack_choice(std::string_view value, const std::vector<std::string>& names);
std::optional<std::string> animation_pack_value(int choice, const std::vector<std::string>& names);

// A model's manifest (<MODEL>.ini, docs/research/animation-packs.md "The manifest"), as far as it is read yet: each
// slot's rules in order (`when style=... class=... combat -> clip` and `default -> clip`), its sets and clip
// settings. A rule with a condition not read yet (swimming, mounted, self) is skipped and logged. Of the clip settings, `loop` and `speed` are read.
struct PackClipSettings {
    std::optional<bool> loop; // loop = yes | no
    float speed = 1.0f;       // speed = 1.25
};
struct PackManifest {
    std::map<std::string, std::vector<PackRule>, std::less<>> slots; // "L01" -> its rules
    std::map<std::string, PackClipSettings, std::less<>> clip_settings; // [clip <name>]: loop and speed so far
    std::map<std::string, PackSet, std::less<>> sets;                   // [set <name>]
    std::vector<std::string> log;
};
PackManifest parse_pack_manifest(std::string_view text);

// The packs every model built from now on takes its clips from (thread safe; set from the settings).
void set_animation_packs(std::vector<std::filesystem::path> folders);
std::vector<std::filesystem::path> animation_packs();
// The keys of the sealed packs (<CODE>.hsglb, core/pack_seal.h) by folder: an installed animation add-on's, from its
// record in addons/installed.txt (the app reads it; thread safe). A folder with none plays only its plain .glb files.
void set_animation_pack_keys(std::vector<std::pair<std::filesystem::path, PackKey>> keys);
std::optional<PackKey> animation_pack_key(const std::filesystem::path& folder);

// Whether the clips the packs laid over models play (/debug_anipack, for comparing a pack's clip with the game's):
// off, every model plays its own clips as if no pack were set, until switched on again. Models keep what the packs
// gave them (CharacterModel::pack_rules, pack_originals), so no model is rebuilt. Thread safe; on at start.
void set_animation_packs_enabled(bool on);
bool animation_packs_enabled();
// /debug_anipack's word: "enable" or "on" -> true, "disable" or "off" -> false (any case), nothing -> the other of
// `now`; anything else -> none.
std::optional<bool> debug_anipack_switch(std::string_view args, bool now);

// Lays the packs' clips over `model`'s. For each pack in order, the model's own file and manifest
// (<code>.glb/.ini), then its donor's (a donor's file reaches the models that borrow from it); a slot the manifest
// gives an animation, or an animation named by a clip code, replaces the model's clip of that code, unless an
// earlier pack or file already did. Files that cannot be read are logged and skipped. Returns how many clips.
std::size_t apply_animation_packs(CharacterModel& model);

// The animations a pack's file holds, by the names read_pack_clips keeps (the part after Blender's last '|').
std::vector<std::string> pack_animation_names(std::span<const std::byte> glb);

// /debug_anipack_play: the animation `name` of the packs' files for `model` (its own, then its donor's, in pack
// order), whether or not a manifest names it, with its [clip] settings if the manifest has them. The name matches
// in any case, whole or without the slot code in front ("RPG_2H_Base_CCombo12" for "C03_RPG_2H_Base_CCombo12")
// when one animation alone ends with it. Reads the disk: call it off the frame's thread.
struct PackAnimation {
    AnimationClip clip;
    std::string name;           // as the file spells it
    std::filesystem::path file; // the .glb it came from
};
struct PackAnimationLookup {
    std::optional<PackAnimation> found;
    // Not found: the files' names that contain `name` (any case), or that it would fit several of; first few.
    std::vector<std::string> near;
    std::size_t files = 0; // the files looked in
};
PackAnimationLookup read_pack_animation(const CharacterModel& model, std::string_view name);
// /debug_anipack_list: each of the packs' files for `model` (its own, then its donor's, in pack order) with the
// animations it holds, in the file's order; `filter` (any case) keeps the names that contain it. Reads the disk.
struct PackAnimationList {
    std::filesystem::path file;
    std::vector<std::string> names;
};
std::vector<PackAnimationList> list_pack_animations(const CharacterModel& model, std::string_view filter = {});
// What read_pack_clips reads of a model (its code, donor, skeleton and rest pose), copied, so a read off the frame's
// thread does not touch a built model a reload may change meanwhile.
CharacterModel pack_skeleton(const CharacterModel& model);

// /debug_anipack reload: the packs' files read again for models already built, without a restart.
//
// `model` stripped of what the packs gave it (each replaced code back to the model's own, the named animations,
// rules and sets gone), then the packs applied again from the disk. Returns how many clips they gave.
std::size_t reapply_animation_packs(CharacterModel& model);
// `fresh` (a copy of `target` that reapply_animation_packs ran on) laid into `target` in place: no clip of `target`
// is erased or moved, so pointers to its clips stay valid while they play. A clip code a pack gave a model that had
// none, and gives no more, keeps the pack's clip until the client restarts.
void merge_pack_reload(CharacterModel& target, CharacterModel&& fresh);
// Every model a library builds is noted (with the mutex its library's dressing reads it under), so a reload can
// reach it. Only weak references are kept.
void note_pack_model(const std::shared_ptr<const CharacterModel>& model, std::shared_ptr<std::recursive_mutex> mutex);
// Starts a reload on the file thread's reader: false when one is still running. finish_animation_pack_reload,
// polled from the frame (or waiting, `wait`), lays the results in once it is done, under each model's mutex.
struct PackReloadResult {
    std::size_t models = 0; // models read again (those a pack has a file for, or had given clips)
    std::size_t clips = 0;  // clips the packs give them now
};
bool start_animation_pack_reload();
std::optional<PackReloadResult> finish_animation_pack_reload(bool wait = false);

} // namespace hailstone::assets
