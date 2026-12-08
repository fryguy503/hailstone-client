#include "app/sound_events.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <span>

#include "assets/actor_model_hooks.h"
#include "audio/audio_system.h"
#include "audio/listener.h"
#include "audio/pcm.h"
#include "audio/sound_control.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "game/mechanics/anim_select.h"
#include "game/weather.h"
#include "game/world_state.h"
#include "net/game_connection.h"

namespace hailstone::app {

namespace {

// The classic animation numbers (OP_Animation's) the movement plays.
constexpr std::int32_t kAnimWalk = 0x11, kAnimRun = 0x12, kAnimJump = 0x13, kAnimSwim = 0x19, kAnimTread = 0x25,
                       kAnimStand = 0x20;

// Same as render/actor_renderer.cpp's choice of the walk and run clips.
constexpr float kIdleBelow = 1.5f, kRunAbove = 26.0f;

float height_of(const game::Spawn& s) { return s.heights.height; } // Height (+0x13c)

// How far past the reach of its sounds a walking spawn is still turned into them (audio::spawn_out_of_hearing): it
// moves between frames, and a step at the edge is quiet anyway.
constexpr float kHearingMargin = 50.0f;

// Spawn::appearance.material[]: the right and the left hand's held model.
constexpr std::size_t kRightHand = 7, kLeftHand = 8;
// A hit's pick among Hit1..Hit4 (game::hit_sounds), and the coin that picks a block sound (0 or 1).
constexpr std::int32_t kFirstHitPick = 1, kLastHitPick = 4, kBlockCoinMask = 1;
// OP_Action damage of a blocked hit (0x514920).
constexpr std::int32_t kBlockedDamage = -1;
// DoSpellEffect's stages: 0 at the cast, 2 at the impact (1 is the projectile).
constexpr std::uint32_t kStageCast = 0, kStageImpact = 2;
// An OP_Animation number from this one on is a new-style code (0x4b15b0 maps it to its old number); 0 is none.
constexpr std::uint8_t kFirstNewStyleAction = 0x4f, kNoAction = 0;
// A remote spawn's speed: velocity is per tick, 20 ticks a second; a clip's run speed scales with its height over the
// standard one, and a spawn walks until it is this much faster than that.
constexpr float kTicksPerSecond = 20.0f, kStandardHeight = 6.0f, kRunSpeedSlack = 1.2f;

// The old spell effects spells.eff holds (SpellEffects_ReadFiles).
constexpr std::size_t kOldSpellEffectCount = 256;

// The Test button of the creature ambient group: the loop sound of a spectre (racedata.txt race 85), played once.
constexpr std::int32_t kTestCreatureAmbient = 3055;

const game::Spawn* find_spawn(const game::WorldState& world, std::uint32_t id) {
    auto it = world.spawns.find(id);
    return it == world.spawns.end() ? nullptr : &it->second;
}

} // namespace

audio::SoundGroup footstep_group(const game::Spawn& s, bool local) {
    if (local) return audio::SoundGroup::OwnFootsteps;
    return s.is_npc && s.pet_owner_id != 0 ? audio::SoundGroup::PetFootsteps : audio::SoundGroup::OtherFootsteps;
}

audio::SoundGroup wave_cue_group(const net::SoundCue& cue) {
    using Context = net::SoundCue::Context;
    switch (cue.context) {
    case Context::Bag: return audio::SoundGroup::OpenBag;
    case Context::BankBag: return audio::SoundGroup::OpenBank;
    case Context::ItemWorn: return audio::SoundGroup::Equip;
    case Context::AAGain: return audio::SoundGroup::AAGain;
    case Context::None: break;
    }
    return static_cast<std::int32_t>(cue.spell) == game::kSoundCoin ? audio::SoundGroup::Money : audio::SoundGroup::None;
}

std::int32_t test_wave(audio::SoundGroup group, std::uint32_t pick) {
    switch (group) {
    case audio::SoundGroup::OwnFootsteps:
    case audio::SoundGroup::PetFootsteps:
    case audio::SoundGroup::OtherFootsteps: // one of the steps a walk picks from, as the next walking would
        return game::kWalkSteps[pick % std::size(game::kWalkSteps)];
    case audio::SoundGroup::CreatureAmbient: return kTestCreatureAmbient;
    case audio::SoundGroup::OpenBag:
    case audio::SoundGroup::OpenBank: return game::kSoundBagOpen;
    case audio::SoundGroup::Money: return game::kSoundCoin;
    case audio::SoundGroup::Thunder: return game::Weather::kThunder1;
    case audio::SoundGroup::Equip: return game::kSoundItemMoved;
    case audio::SoundGroup::AAGain: return game::kSoundEndQuest;
    case audio::SoundGroup::LevelUp: return game::kSoundLevelUp;
    case audio::SoundGroup::Beep: // no wave id: the chosen Beep sound (ClientApp::beep_command)
    case audio::SoundGroup::None:
    case audio::SoundGroup::Count: break;
    }
    return 0;
}

SoundEvents::SoundEvents(audio::AudioSystem& audio, const GameDir& game) : audio_(audio) {
    if (auto fx = game.read("spellsnew.eff")) spell_effects_ = assets::parse_spell_effect_sounds(*fx);
    // SpellEffects_ReadFiles: the 256 old effects of spells.eff (0xae8 bytes each).
    if (auto old = game.read("spells.eff")) {
        std::span<const std::byte> bytes(*old);
        for (std::size_t at = 0; at + game::kOldSpellEffectSize <= bytes.size() && old_effects_.size() < kOldSpellEffectCount;
             at += game::kOldSpellEffectSize)
            old_effects_.push_back(game::old_spell_effect_sounds(bytes.subspan(at, game::kOldSpellEffectSize)));
    }
}

void SoundEvents::reset() {
    spawns_.clear();
    cast_sounds_.clear();
}

namespace {
// How long a cast sound fades out over as its cast ends, and how long past its cast time it may run waiting for the
// landing (Hailstone's).
constexpr std::int32_t kCastSoundFadeMs = 200;
constexpr std::uint32_t kCastSoundSlackMs = 250;
} // namespace

void SoundEvents::end_cast_sounds(std::uint32_t caster, std::uint32_t spell) {
    std::erase_if(cast_sounds_, [&](const CastSound& s) {
        if (s.caster != caster || (spell != 0 && s.spell != spell)) return false;
        audio_.fade_out(s.voice, kCastSoundFadeMs);
        return true;
    });
}

void SoundEvents::end_due_cast_sounds() {
    std::erase_if(cast_sounds_, [&](const CastSound& s) {
        if (!audio_.sound_playing(s.voice)) return true;
        if (static_cast<std::int32_t>(now_ms_ - s.ends_ms) < 0) return false;
        audio_.fade_out(s.voice, kCastSoundFadeMs);
        return true;
    });
}

std::string SoundEvents::play_kind(const game::Spawn& s, std::size_t kind,
                                   const std::optional<assets::ActorSound>& sound, bool eq, bool local) {
    if (kind >= game::kSoundKinds) return {};
    if (sound) {
        auto pcm = decoded(game::StageSound{sound->name, sound->data, false});
        if (!pcm) return {};
        const glm::vec3 at = s.display_valid ? s.display_position : s.position;
        audio_.play_sound(std::move(pcm), audio::spawn_sound_control(at, height_of(s), local));
        return sound->name;
    }
    const game::SpawnSounds ids = eq ? audio_.spawn_sounds(s.race, s.gender) : race_sounds(s);
    const std::int32_t wave = ids.ids[kind];
    if (wave == 0) return {};
    play_at(s, wave, local);
    return wave >= kRaceSoundIds ? std::string("its race's sound") : "EQ wave " + std::to_string(wave);
}

game::SpawnSounds SoundEvents::race_sounds(const game::Spawn& s) {
    game::SpawnSounds ids = audio_.spawn_sounds(s.race, s.gender);
    const std::uint64_t kinds = assets::extra_race_sound_kinds(s.race);
    for (std::size_t k = 0; k < game::kSoundKinds; ++k)
        if (kinds & (std::uint64_t{1} << k)) ids.ids[k] = kRaceSoundIds + s.race * 64 + static_cast<std::int32_t>(k);
    return ids;
}

void SoundEvents::play_at(const game::Spawn& s, std::int32_t wave, bool local, int volume_percent) {
    if (wave == 0 || volume_percent <= audio::kSilentPercent) return;
    if (wave >= kRaceSoundIds) {
        // A race's own sound: one of its files by weight (none: the kind is silent).
        const auto race = static_cast<std::uint32_t>((wave - kRaceSoundIds) / 64);
        const auto kind = static_cast<std::uint8_t>((wave - kRaceSoundIds) % 64);
        const auto roll = static_cast<std::uint32_t>(rand_.between(0, 32767));
        const auto sound = assets::find_extra_race_sound(race, kind, roll);
        if (!sound) return;
        auto pcm = decoded(game::StageSound{sound->name, sound->data, false});
        if (!pcm) return;
        audio::SoundControl c =
            audio::spawn_sound_control(s.display_valid ? s.display_position : s.position, height_of(s), local);
        if (volume_percent < audio::kFullVolumePercent)
            c.volume *= audio::option_volume_factor(volume_percent, c.positional());
        audio_.play_sound(std::move(pcm), c);
        return;
    }
    // PlayerClient::PlaySound: the spawn's position, its height for the distances.
    audio::SoundControl c =
        audio::spawn_sound_control(s.display_valid ? s.display_position : s.position, height_of(s), local);
    if (volume_percent < audio::kFullVolumePercent) c.volume *= audio::option_volume_factor(volume_percent, c.positional());
    audio_.play_wave(wave, c);
}

void SoundEvents::animation(const game::Spawn& s, std::int32_t action, bool local, const LocalMotion* me,
                            std::uint32_t now_ms, SpawnState& st) {
    const game::SpawnSounds ids = race_sounds(s);
    game::AnimationSoundInput in;
    in.action = action;
    in.local = local;
    in.race = s.race;
    in.right_holding = game::held_type(s.appearance.material[kRightHand]);
    in.left_holding = game::held_type(s.appearance.material[kLeftHand]);
    in.spawn_type = s.is_corpse ? 2 : s.is_npc ? 1 : 0;
    in.stand_state = s.stand_state;
    in.hp = s.hp_percent;
    // LegalPlayerRace(-1): the spawn's race up to 12 (signed: 0 and negatives too), or 128, 130, 330, 522.
    in.legal_player_race = audio::legal_player_race(-1, s.race);
    if (me) {
        in.sneaking = me->sneaking;
        in.flying = me->flying;
    }
    auto random = [this](std::int32_t low, std::int32_t high) { return rand_.between(low, high); };
    game::AnimationSounds out = game::animation_sounds(ids, in, st.anim, now_ms, random);
    // Hailstone: the sounds of a movement animation (steps, jumps, strokes) are footsteps, with their own volumes.
    const audio::SoundGroup group = footstep_group(s, local);
    const int volume =
        game::is_movement_animation(action) ? audio_.settings().individual[group] : audio::kFullVolumePercent;
    for (std::int32_t w : out.play) {
        // The local player's (and its mount's) sound is not restarted while it plays.
        if (out.only_if_not_playing && audio_.wave_playing(w)) continue;
        play_at(s, w, local, volume);
    }
    if (out.loop && !local) {
        // SetCurrentLoopSound: 0 means the Loop3d sound; nothing for corpses.
        std::int32_t loop = *out.loop == 0 ? ids[game::SoundKind::Loop3d] : *out.loop;
        if (in.spawn_type > 1) loop = 0;
        // A race's own loop sound (an M2 creature's) is not looped yet: no loop (docs/m2-models.md "Creature sounds").
        if (loop >= kRaceSoundIds) loop = 0;
        st.loop = loop;
        st.loop_is_step = out.loop_is_step;
    }
}

void SoundEvents::hit_cue(net::GameConnection& conn, const net::SoundCue& c) {
    const game::WorldState& world = conn.world();
    const game::Spawn* d = find_spawn(world, c.target);
    if (!d) return;
    const bool local = c.target == my_id_;
    // Hailstone, not in the original: audio.npc_hits turns an NPC's hit, block and dodge sounds down.
    const int volume = d->is_npc && !local ? audio_.settings().npc_hits : audio::kFullVolumePercent;
    if (c.damage > 0) {
        game::HitInput in;
        in.damage = c.damage;
        in.defender_is_me = local;
        in.defender_hp = static_cast<std::int32_t>(conn.own_hp().cur); // Cur_HP, the items' HP included
        in.defender_level = d->level;
        in.defender_corpse = d->is_corpse;
        in.environment = c.environment;
        for (std::int32_t w : game::hit_sounds(race_sounds(*d), in, rand_.between(kFirstHitPick, kLastHitPick)))
            play_at(*d, w, local, volume);
    } else if (c.damage == kBlockedDamage) {
        const game::Spawn* a = find_spawn(world, c.source);
        std::int32_t right = a ? game::held_type(a->appearance.material[kRightHand]) : 0;
        play_at(*d, game::block_sound(right, game::held_type(d->appearance.material[kRightHand]),
                                      game::held_type(d->appearance.material[kLeftHand]), rand_() & kBlockCoinMask),
                local, volume);
    } else if (auto w = game::miss_sound(c.damage)) {
        play_at(*d, *w, local, volume);
    }
}

void SoundEvents::spell_cue(net::GameConnection& conn, const net::SoundCue& c) {
    // DoSpellEffect @0x522500 (game/sound_rules.h): CEverQuest::StartCasting runs stage 0 with the casting
    // spawn as caster and target; PlayerZoneClient::IWasHit runs stage 2 for every OP_Action 231 (both
    // copies) with the packet's source as caster and the struck spawn as target.
    const game::SpellData* sp = conn.spell_table().get(c.spell);
    if (!sp) return;
    const game::WorldState& world = conn.world();
    bool cast = c.kind == net::SoundCue::Kind::BeginCast;
    const game::Spawn* caster = find_spawn(world, c.source);
    const game::Spawn* target = cast ? caster : find_spawn(world, c.target);
    // Hailstone: an extension's sounds for the stage (an M2 spell look's kit sounds, game/effect_hooks.h), at the
    // caster or the struck spawn, in place of the game's sound or beside it.
    if (game::effect_source_count() > 0) {
        game::SpellStageRequest request;
        request.spell = c.spell;
        request.effect = sp->spell_anim >= 1 ? static_cast<std::uint32_t>(sp->spell_anim) : 0;
        request.stage = cast ? game::EffectStage::Cast : game::EffectStage::Impact;
        bool replaces = false;
        std::vector<game::StageSound> sounds;
        // A cast ends the caster's cast before it, and a landing the cast of its spell (not a proc's landing in
        // the middle of another cast): their sounds stop.
        end_cast_sounds(c.source, cast ? 0 : c.spell);
        if (game::start_extra_spell_sound(request, sounds, replaces)) {
            for (const game::StageSound& s : sounds) {
                const bool on_caster = s.on_caster || cast || !target;
                const game::Spawn* on = on_caster ? caster : target;
                if (!on) continue;
                const std::uint32_t voice = play_extra_at(*on, s, (on_caster ? c.source : c.target) == my_id_);
                // The cast's own sound lasts as long as the cast does.
                if (voice && cast)
                    cast_sounds_.push_back({c.source, c.spell, voice,
                                            now_ms_ + static_cast<std::uint32_t>(std::max(c.cast_ms, 0)) +
                                                kCastSoundSlackMs});
            }
            if (replaces) return;
        }
    }
    game::SpellEffectStageInput in;
    in.stage = cast ? kStageCast : kStageImpact;
    in.have_caster = caster != nullptr;
    in.have_target = target != nullptr;
    // SpellMgr_SetSpellExtraData: the new record by SpellAnim (1..count, with a name), the old by spaindex.
    if (sp->spell_anim >= 1 && static_cast<std::size_t>(sp->spell_anim) < spell_effects_.size() &&
        !spell_effects_[static_cast<std::size_t>(sp->spell_anim)].name.empty()) {
        const auto& fx = spell_effects_[static_cast<std::size_t>(sp->spell_anim)];
        in.have_new_record = true;
        in.stage_sounds = {fx.cast, fx.projectile, fx.impact};
    }
    if (sp->spa_index >= 0 && static_cast<std::size_t>(sp->spa_index) < old_effects_.size()) {
        in.have_old_record = true;
        if (!in.have_new_record) in.stage_sounds = old_effects_[static_cast<std::size_t>(sp->spa_index)];
    }
    game::SpellEffectStage out = game::spell_effect_stage(in);
    if (!out.sound) return;
    const game::Spawn* at = out.sound_at_target ? target : caster;
    std::uint32_t at_id = out.sound_at_target ? (cast ? c.source : c.target) : c.source;
    play_at(*at, *out.sound, at_id == my_id_);
}

std::shared_ptr<const audio::Pcm> SoundEvents::decoded(const game::StageSound& sound) {
    auto it = extra_sounds_.find(sound.name);
    if (it == extra_sounds_.end()) {
        std::shared_ptr<const audio::Pcm> pcm;
        if (sound.data)
            if (auto d = audio::decode_sound(*sound.data)) pcm = std::make_shared<const audio::Pcm>(std::move(*d));
        if (!pcm) log::warn("spell sound {}: not a sound file that decodes (WAV or MP3)", sound.name);
        it = extra_sounds_.emplace(sound.name, std::move(pcm)).first;
    }
    return it->second;
}

std::uint32_t SoundEvents::play_extra_at(const game::Spawn& s, const game::StageSound& sound, bool local) {
    auto pcm = decoded(sound);
    if (!pcm) return 0;
    // As PlayerClient::PlaySound places a spawn's: its position, its height for the distances.
    const glm::vec3 at = s.display_valid ? s.display_position : s.position;
    return audio_.play_sound(std::move(pcm), audio::spawn_sound_control(at, height_of(s), local));
}

void SoundEvents::set_placed_loops(const std::vector<game::PlacedStageSound>& sounds) {
    std::vector<std::uint32_t> keys;
    for (const game::PlacedStageSound& s : sounds) {
        auto pcm = decoded(s.sound);
        if (!pcm) continue;
        audio_.set_sound_loop(s.key, std::move(pcm), s.position);
        keys.push_back(s.key);
    }
    audio_.drop_sound_loops_except(keys);
}

void SoundEvents::death_cue(net::GameConnection& conn, const net::SoundCue& c) {
    const game::Spawn* s = find_spawn(conn.world(), c.target);
    if (!s) return;
    // The corpse's state is what the cue reaches: its Type is 2+, so the player-only HP/stand check does not apply.
    const std::uint8_t spawn_type = s->is_corpse ? 2 : s->is_npc ? 1 : 0;
    play_at(*s, game::death_sound(race_sounds(*s), spawn_type, s->stand_state, s->hp_percent,
                                  s->race),
            c.target == my_id_);
}

void SoundEvents::play_cue(net::GameConnection& conn, const net::SoundCue& c) {
    log::debug("sound cue {} source {} target {} damage {} spell {}", static_cast<int>(c.kind), c.source, c.target,
               c.damage, c.spell);
    switch (c.kind) {
    case net::SoundCue::Kind::Wave:
        audio_.play_group_2d(static_cast<std::int32_t>(c.spell), wave_cue_group(c));
        break;
    case net::SoundCue::Kind::NewMail:
        audio_.play_named_2d("YouveGotMail");
        break;
    case net::SoundCue::Kind::LevelUp:
        audio_.play_group_2d(game::kSoundLevelUp, audio::SoundGroup::LevelUp);
        break;
    case net::SoundCue::Kind::Door:
        for (std::int32_t w : game::door_sounds(c.door_type, c.door_state))
            audio_.play_wave(w, audio::location_sound_control(c.position));
        break;
    case net::SoundCue::Kind::Hit:
        hit_cue(conn, c);
        break;
    case net::SoundCue::Kind::BeginCast:
    case net::SoundCue::Kind::SpellLanded:
        spell_cue(conn, c);
        break;
    case net::SoundCue::Kind::CastInterrupted:
        end_cast_sounds(c.source);
        break;
    case net::SoundCue::Kind::Death:
        death_cue(conn, c);
        break;
    case net::SoundCue::Kind::SpawnWave:
        // PlayerClient::PlaySound(wave) at a spawn (HitBySpell's Teleport sound).
        if (const game::Spawn* at = find_spawn(conn.world(), c.target))
            play_at(*at, static_cast<std::int32_t>(c.spell), c.target == my_id_);
        break;
    case net::SoundCue::Kind::PositionalWave:
        if (const auto* at = find_spawn(conn.world(), c.target)) {
            audio::SoundControl control;
            control.position = at->display_valid ? at->display_position : at->position;
            control.min_distance = control.max_distance = 100.0f;
            audio_.play_wave(static_cast<std::int32_t>(c.spell), control);
        }
        break;
    }
}

void SoundEvents::update_local(const game::Spawn& s, const LocalMotion& me, std::uint32_t now_ms, SpawnState& st) {
    // The local player's movement animation (and its jump).
    std::int32_t a = kAnimStand;
    if (me.wet) a = me.moving ? kAnimSwim : kAnimTread;
    else if (me.moving) a = me.running ? kAnimRun : kAnimWalk;
    if (me.jumped) animation(s, kAnimJump, true, &me, now_ms, st);
    animation(s, a, true, &me, now_ms, st);
    const int own = audio_.settings().individual[audio::SoundGroup::OwnFootsteps];
    for (std::int32_t w : game::landing_sounds(me.land_sound, me.fall_damage)) play_at(s, w, true, own);
    // PlayerClient::SetFeetWetness @0x59ec30 (in into water and out of it).
    for (std::int32_t w : me.water_sounds) play_at(s, w, true);
}

void SoundEvents::update_remote(const game::Spawn& s, const glm::vec3& listener, std::uint32_t now_ms, SpawnState& st) {
    if (s.is_corpse) {
        st.loop = 0;
        return;
    }
    if (audio::spawn_out_of_hearing(listener, s.display_valid ? s.display_position : s.position, height_of(s),
                                    kHearingMargin))
        return;
    // Hailstone, a deliberate difference: a spawn walking beyond the reach of its sounds (muted there, as
    // the original's are) is not turned into them each frame; its steps and loop pick up on its first frame
    // in reach. The original plays the muted steps, each holding one of pool 0's voices while it lasts
    // (docs/mechanics.md "Listener, music, spell sounds and spell gems"). OP_Animation's sounds above play
    // wherever the spawn is.
    // Hailstone (game::Spawn::stalled): no steps from a spawn that has stayed in one place for a second.
    float speed = s.stalled ? 0.0f
                            : std::sqrt(s.velocity.x * s.velocity.x + s.velocity.y * s.velocity.y) * kTicksPerSecond; // per second
    float scale = height_of(s) / kStandardHeight;
    std::int32_t a = speed < kIdleBelow ? kAnimStand : speed < kRunAbove * scale / kRunSpeedSlack ? kAnimWalk : kAnimRun;
    if (a != st.anim.animation || a != kAnimStand) animation(s, a, false, nullptr, now_ms, st);
}

void SoundEvents::update_spawn(std::uint32_t id, const game::Spawn& s, bool local, const LocalMotion& me,
                               const glm::vec3& listener, std::uint32_t now_ms) {
    SpawnState& st = spawns_.get(id, s.incarnation); // a new spawn under an old id starts afresh
    // A new-style code (a missile's launch on a new-style source) sounds as its old-style number, as
    // 0x4b15b0 remaps it before PlayAnimationSound.
    const std::uint8_t action = s.action >= kFirstNewStyleAction ? game::mechanics::new_to_old_anim(s.action) : s.action;
    if (st.seq_seen && s.action_seq != st.action_seq && action != kNoAction)
        animation(s, action, local, local ? &me : nullptr, now_ms, st);
    st.action_seq = s.action_seq;
    st.seq_seen = true;
    constexpr std::uint32_t timed_gasp_interval_ms = 2500;
    if (s.animation_sound_until_ms && !s.is_corpse && s.race != 127 &&
        net::GameConnection::now_ms() < s.animation_sound_until_ms &&
        (!st.last_timed_gasp_ms || now_ms - st.last_timed_gasp_ms > timed_gasp_interval_ms)) {
        const auto wave = race_sounds(s)[game::SoundKind::Gasp2];
        if (wave > 0 && rand_.between(1, 100) <= 20) {
            play_at(s, wave, local, audio_.settings().individual[audio::SoundGroup::CreatureAmbient]);
            st.last_timed_gasp_ms = now_ms;
        }
    }
    if (local) {
        update_local(s, me, now_ms, st);
        return;
    }
    update_remote(s, listener, now_ms, st);
    if (st.loop != 0) {
        // Hailstone: a walk loop is on its spawn's footstep volume as the spawn is now (a pet's, or anyone else's); any
        // other loop (its ambient or idle sound) is on the creature ambient volume.
        const audio::SoundGroup group =
            st.loop_is_step ? footstep_group(s, false) : audio::SoundGroup::CreatureAmbient;
        audio_.set_spawn_loop(id, st.loop, s.display_valid ? s.display_position : s.position, height_of(s),
                              audio_.settings().individual[group]);
        alive_.push_back(id);
    }
}

void SoundEvents::update(net::GameConnection& conn, const LocalMotion& me, std::uint32_t now_ms) {
    const game::WorldState& world = conn.world();
    my_id_ = world.player_id;
    now_ms_ = now_ms;
    for (const net::SoundCue& c : conn.take_sound_cues()) play_cue(conn, c);
    end_due_cast_sounds();

    alive_.clear();
    const glm::vec3 listener = audio_.listener();
    for (const auto& [id, s] : world.spawns) update_spawn(id, s, id == my_id_, me, listener, now_ms);
    audio_.drop_spawn_loops_except(alive_);
    // Every spawn has its state (made above), so the two differ in size exactly when some have gone.
    if (spawns_.size() != world.spawns.size()) spawns_.prune(world.spawns);
}

} // namespace hailstone::app
