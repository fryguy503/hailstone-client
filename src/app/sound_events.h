#pragma once

// Turns what happens in the zone into sounds (game/sound_rules.h picks the
// wave, audio/ plays it): the connection's sound cues (hits, level up, doors,
// casting), the spawns' animations (OP_Animation and their walking), and the
// local player's steps, jumps and landings.

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "assets/actor_model_hooks.h"
#include "assets/sound_files.h"
#include "audio/individual_sounds.h"
#include "audio/sound_control.h"
#include "game/effect_hooks.h"
#include "game/sound_rules.h"
#include "game/spawn_states.h"
#include "game/world_state.h"

namespace hailstone {
class GameDir;
}
namespace hailstone::net {
class GameConnection;
struct SoundCue;
}
namespace hailstone::audio {
class AudioSystem;
struct Pcm;
}

namespace hailstone::app {

// Hailstone: the Individual Sounds volume group (audio/individual_sounds.h) of
//   - a spawn's footsteps: the local player's, a pet's (an NPC with an owner), anyone else's;
//   - a Wave cue of the connection: the coin wave, and the cue's context (a bag opening, an item put on or off);
// and the wave the Test button of a group plays.
audio::SoundGroup footstep_group(const game::Spawn& s, bool local);
audio::SoundGroup wave_cue_group(const net::SoundCue& cue);
// `pick` varies the footstep (the Test button counts up).
std::int32_t test_wave(audio::SoundGroup group, std::uint32_t pick = 0);

class SoundEvents {
public:
    SoundEvents(audio::AudioSystem& audio, const GameDir& game);

    // What the local player's body did this frame (app/player_movement.h's Frame).
    struct LocalMotion {
        bool moving = false, running = true, wet = false, flying = false, sneaking = false;
        bool jumped = false, land_sound = false;
        std::vector<std::int32_t> water_sounds; // the feet's region type changed (0x59ec30)
        std::optional<std::int32_t> fall_damage;
    };

    // Once a frame in the zone, after the connection's update.
    void update(net::GameConnection& conn, const LocalMotion& me, std::uint32_t now_ms);
    // The extensions' sounds playing at a place this frame (the missile looks' loops, SpellParticles::flying_sounds):
    // each loops there; one no longer given fades out.
    void set_placed_loops(const std::vector<game::PlacedStageSound>& sounds);
    void reset(); // zone change
    // Hailstone (/debug_m2_creature_change sound): sound kind `kind` (game::SoundKind) of spawn `s` now, where it is:
    // `sound` when given (a look's creature sound), else with `eq` its EQ race's own, else as it plays in game (its
    // race's own sound, else EQ's). What played ("fileid\\5001.ogg", "EQ wave 147", "its race's sound"), or empty
    // when that kind has none.
    std::string play_kind(const game::Spawn& s, std::size_t kind, const std::optional<assets::ActorSound>& sound,
                          bool eq, bool local);

private:
    struct SpawnState {
        std::uint32_t action_seq = 0;
        std::uint32_t last_timed_gasp_ms = 0;
        bool seq_seen = false;
        game::AnimationSoundState anim;
        std::int32_t loop = 0;
        bool loop_is_step = false; // `loop` is the spawn's own walk sound: on its current footstep group's volume
        glm::vec3 last_position{0.0f};
        double last_time = 0.0;
    };
    // `volume_percent`: a volume option on top of the sound's own (audio::option_volume_factor). A wave id from
    // kRaceSoundIds up is a race's own sound (race_sounds), played from its extension's files.
    void play_at(const game::Spawn& s, std::int32_t wave, bool local, int volume_percent = audio::kFullVolumePercent);
    // Hailstone: a spawn's sound ids (AudioSystem::spawn_sounds), with the kinds an extension gives its race sounds
    // of its own for (assets::extra_race_sound_kinds: an M2 race's creature sounds) as ids from kRaceSoundIds up,
    // kRaceSoundIds + race * 64 + kind, which the game's rules pass on as they are.
    game::SpawnSounds race_sounds(const game::Spawn& s);
    static constexpr std::int32_t kRaceSoundIds = 1'000'000'000;
    void animation(const game::Spawn& s, std::int32_t action, bool local, const LocalMotion* me, std::uint32_t now_ms,
                   SpawnState& st);
    // update()'s parts: one sound cue of the connection, and one spawn's sounds this frame.
    void play_cue(net::GameConnection& conn, const net::SoundCue& cue);
    void hit_cue(net::GameConnection& conn, const net::SoundCue& cue);
    void spell_cue(net::GameConnection& conn, const net::SoundCue& cue);
    void death_cue(net::GameConnection& conn, const net::SoundCue& cue);
    // An extension's sound (an M2 spell look's kit sound) at a spawn, decoded once by its name; its voice, or 0.
    std::uint32_t play_extra_at(const game::Spawn& s, const game::StageSound& sound, bool local);
    // Such a sound, decoded once by its name; null when it does not decode.
    std::shared_ptr<const audio::Pcm> decoded(const game::StageSound& sound);
    // Fades out the sounds of `caster`'s cast (of spell `spell` only, when not 0); and those whose cast time is up.
    void end_cast_sounds(std::uint32_t caster, std::uint32_t spell = 0);
    void end_due_cast_sounds();
    void update_spawn(std::uint32_t id, const game::Spawn& s, bool local, const LocalMotion& me, const glm::vec3& listener,
                      std::uint32_t now_ms);
    void update_local(const game::Spawn& s, const LocalMotion& me, std::uint32_t now_ms, SpawnState& st);
    void update_remote(const game::Spawn& s, const glm::vec3& listener, std::uint32_t now_ms, SpawnState& st);

    audio::AudioSystem& audio_;
    std::vector<assets::SpellEffectSounds> spell_effects_;           // SpellsNew.eff
    std::vector<std::array<std::int32_t, 3>> old_effects_;           // spells.eff's stage sounds
    // The extensions' sounds, decoded, by name (null: it did not decode).
    std::unordered_map<std::string, std::shared_ptr<const audio::Pcm>> extra_sounds_;
    // The extensions' sounds of a cast going on (a precast kit's, on its caster): faded out as the cast ends, by its
    // cast time, its landing, an interrupt or the caster's next cast.
    struct CastSound {
        std::uint32_t caster = 0;
        std::uint32_t spell = 0;
        std::uint32_t voice = 0;
        std::uint32_t ends_ms = 0;
    };
    std::vector<CastSound> cast_sounds_;
    std::uint32_t now_ms_ = 0;
    game::SpawnStates<SpawnState> spawns_; // by spawn id and incarnation
    std::uint32_t my_id_ = 0; // the local player's spawn id, this frame
    std::vector<std::uint32_t> alive_; // the spawns with a loop this frame (kept for its capacity)
    audio::CrtRand rand_{static_cast<std::uint32_t>(0x5eed)};
};

} // namespace hailstone::app
