#pragma once

// Hailstone (not in the original): breath that steams in the cold. While snow falls, or lies on the ground, and in the
// frozen zones (kColdZones) in any weather, each living spawn near the camera breathes out a short puff of mist from
// its mouth spell point every few seconds, quicker while it runs. The original has nothing of the kind; the look, the
// rhythm, the cold zones and who breathes are this client's own (docs/graphics.md, "Particles: breath in the cold").
//
// The puff is the actor file's own cold mist (ActorEmittersNew.edd "cool_ice10", else "cool_ice02": the mist an ice
// blade gives off, IT12316's), copied and made into a short burst that blows out of the mouth and rises. Nothing is
// shipped: without either record there is no breath.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "assets/spell_effects.h"

namespace hailstone::game {

// The actor file's records the puff is made from, in the order tried.
inline constexpr std::string_view kBreathMistNames[] = {"cool_ice10", "cool_ice02"};

inline constexpr float kBreathRange = 80.0f;          // units from the camera
inline constexpr std::size_t kMaxBreathers = 16;      // the nearest ones breathe
// Each breath's length, seconds: anywhere in the range, standing or walking (calm) and running (hurried).
inline constexpr float kBreathCalmMin = 3.0f, kBreathCalmMax = 5.0f;
inline constexpr float kBreathHurriedMin = 2.5f, kBreathHurriedMax = 3.5f;
inline constexpr float kBreathHurriedSpeed = 20.0f;   // units a second (horizontal) from which a spawn is hurried
// Each breath's strength (its puff's opacity and particle count) is between these, most near the middle.
inline constexpr float kBreathWeakest = 0.55f, kBreathStrongest = 1.35f;

// The zones cold enough for breath in any weather, by short name (OP_NewZone's, so a zone a server adds past the
// RoF2 table counts too): Everfrost Peaks, Permafrost Keep, the Crystal Caverns, Velious's frozen zones, the Torment
// of Velious versions (the "two" zones) and The Serpent's Spine's Icefall Glacier, Valdeholm and Frostcrypt.
inline constexpr std::string_view kColdZones[] = {
    "everfrost",     "permafrost",     "iceclad",     "eastwastes",      "greatdivide", "westwastes",
    "cobaltscar",    "kael",           "frozenshadow", "velketor",       "crystal",     "icefall",
    "valdeholm",     "frostcrypt",     "eastwastestwo", "greatdividetwo", "kaeltwo",    "frozenshadowtwo",
    "velketortwo",   "crystaltwoa",    "crystaltwob",
};
// Whether the zone of the short name (any case) is one of kColdZones.
bool cold_zone(std::string_view short_name);

// Whether a spawn of the body type (game::CharacterProperty) breathes: humanoids, giants, animals, monsters and
// dragons. Undead, constructs, elementals, summoned pets, plants, objects and the rest do not.
bool breathes(std::uint32_t body_type);
// Whether a spawn breathes now: of a body type that breathes, not a corpse, and not lying down as in feign death
// (stand state 115, net::kStandLying), so a feigned death does not give itself away.
bool breathing_now(std::uint32_t body_type, bool corpse, std::uint32_t stand_state);

// The puff, from the actor file's mist: a 0.45 s burst from a small box at the mouth, blown out along the point's
// axis, rising a little and spreading as it fades over 1.6 s. Its particles stay where they were breathed out.
assets::EmitterDefinition breath_definition(const assets::EmitterDefinition& mist);

// How far to lower the breath below the mouth spell point, along the point's z (bone space, as SPOffsets.ini's
// ZOffset). A classic model's mouth on <code>HEAD_POINT_TRACK takes SPOffsets.ini [<code>]'s offsets; the stock file
// lowers most human-sized races' by 0.3 to 1 (ERM -0.5, HIM -0.4, BAM -1) but has no [HUM] or [HUF], whose mouths then
// sit at the head point's height, too high for breath. Those two are lowered by about their neighbours' -0.45 and
// -0.4; any other model, a model whose ini section gives a ZOffset, and a Luclin or EQG model (whose mouth is on
// HEHEAD or its own .pts) keep the point as it is. `mouth_bone`: the bone the mouth point hangs from.
float breath_mouth_drop(std::string_view mouth_bone, bool ini_z_offset);

// The first of kBreathMistNames in the definitions, as an index.
std::optional<std::size_t> find_breath_mist(std::span<const assets::EmitterDefinition> definitions);

// A spawn that may breathe this frame (already filtered by breathes(), not a corpse, drawn).
struct Breather {
    std::uint32_t id = 0;
    glm::vec3 position{0.0f}; // where it is drawn
    float distance = 0.0f;    // from the camera
};

// A breath out: whose, and how strong (kBreathWeakest .. kBreathStrongest).
struct Breath {
    std::uint32_t id = 0;
    float strength = 1.0f;
};

// Each breather's rhythm. step() names the spawns that breathe out this frame.
class Breathing {
public:
    // `cold`: breath shows. Off, every rhythm is dropped and nothing breathes. The nearest kMaxBreathers within
    // kBreathRange keep a rhythm; one that leaves them starts a new one when it comes back. A new rhythm starts part
    // way through a breath (by the spawn's id), so spawns that come together do not breathe in step.
    std::span<const Breath> step(float dt, bool cold, std::span<const Breather> near);
    void clear();
    std::size_t tracked() const { return rhythm_.size(); }

private:
    struct Rhythm {
        float until = 0.0f;    // seconds to the next breath
        std::uint32_t breaths = 0;
        glm::vec3 last{0.0f};  // the position last frame
        float speed = 0.0f;    // horizontal, eased
        bool seen = false;
    };
    static float length(std::uint32_t id, std::uint32_t breath, bool hurried);
    static float strength(std::uint32_t id, std::uint32_t breath);
    std::unordered_map<std::uint32_t, Rhythm> rhythm_;
    std::vector<Breather> picked_;
    std::vector<Breath> due_;
};

} // namespace hailstone::game
