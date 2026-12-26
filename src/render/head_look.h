#pragma once

// Head tracking, Hailstone's own (look-only, display.head_tracking): a model whose head hangs from a neck (the Luclin
// player models, the old-world ones, the EQG ones and most creatures) turns its neck and head toward whom it looks at,
// within a cone, eased from frame to frame. The original turns no heads (RoF2's actors play their clips as they
// are); nothing here touches a game rule or a packet. docs/graphics.md "Head tracking".
//
// Who looks at whom comes from what the client knows: the player's target, the target's target (OP_TargetHoTT) and
// the pet's target (OP_PetHoTT). The server does not say whom other spawns are targeting, so an NPC that looks at
// nobody else looks at the nearest player character close to it and in front of it (display.npc_looks).

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::assets { struct CharacterModel; }
namespace hailstone::game { struct Spawn; struct WorldState; }

namespace hailstone::render {

namespace head_look_limits {
inline constexpr float kDegrees = 3.14159265358979f / 180.0f;
// The cone the head follows within, from the body's front: further round it looks ahead again.
inline constexpr float kMaxYaw = 55.0f * kDegrees;
// Once looking, it keeps looking until the aim is this far round, so an aim at the edge does not flick it.
inline constexpr float kReleaseYaw = 70.0f * kDegrees;
inline constexpr float kMaxPitchUp = 40.0f * kDegrees;
inline constexpr float kMaxPitchDown = 30.0f * kDegrees;
// The share of the turn the neck takes; the head takes the rest.
inline constexpr float kNeckShare = 0.3f;
// A HEAD_NECK chain (HeadLook::neck_chain) is followed this many bones down at most.
inline constexpr std::int32_t kMaxNeckChain = 8;
// The easing: a critically damped spring of about this time, no faster than kMaxSpeed.
inline constexpr float kSmoothSeconds = 0.25f;
inline constexpr float kMaxSpeed = 300.0f * kDegrees; // radians a second
// Further apart than this (eye to eye, world units), it looks ahead.
inline constexpr float kRange = 150.0f;
// A dead spawn is looked at this part of its ViewHeight above its feet: the body lying there (head_look_eye).
inline constexpr float kLyingEye = 0.15f;
// An NPC looks at a player character this near (eye to eye, world units), and keeps looking until they are further
// than kNearKeep, so one standing at the edge does not flick it.
inline constexpr float kNearRange = 15.0f;
inline constexpr float kNearKeep = 18.0f;
// Whether a wall is between the two is cast again this often (seconds), and at once for someone new.
inline constexpr float kSightEvery = 0.1f;
} // namespace head_look_limits

// What the app knows of the targets this frame (ActorRenderer / PortableActors set_head_look).
struct HeadLookTargets {
    bool enabled = false;               // display.head_tracking
    // GameConnection::target_of_target (OP_TargetHoTT) when it came for the target selected now
    // (GameConnection::target_of_target_known); 0 none or not known.
    std::uint32_t target_of_target = 0;
    std::uint32_t pet = 0;              // the player's pet (PetState::focused), 0 none
    std::uint32_t pet_target = 0;       // its target (OP_PetHoTT), 0 none
    bool npcs = false;                  // display.npc_looks: NPCs look at player characters near them
    // The zone's living player characters (head_look_players), gathered once a frame so that each NPC searches them
    // and not every spawn; none: head_near_at searches the whole zone.
    std::optional<std::vector<std::uint32_t>> players;
    // Whether nothing of the world (the zone, its objects, its doors) is between two points, eye to eye; null:
    // nothing ever is. Nobody looks at someone through a wall.
    std::function<bool(const glm::vec3& from, const glm::vec3& to)> in_sight;
    // Whether a spawn is invisible (or hidden) as the client knows it, the name plates' "(Name)"; null: nobody is.
    // No NPC looks at someone invisible.
    std::function<bool(std::uint32_t id)> invisible;
    // Where a spawn's head was drawn last (its head joint as it stands, placed as it was drawn: its size and position
    // as seen), set by the renderer; none, or null: its ViewHeight eye (head_look_eye). A look aims at it, so a pet
    // drawn small is looked at where its head is, not where its race's height puts its eyes.
    std::function<std::optional<glm::vec3>(std::uint32_t id)> head_at;
};

// The turn a pose takes (PoseInput::look), in the model's space (+X its front, +Z up): yaw counterclockwise about
// +Z, pitch up. `neck` (-1: none) takes kNeckShare of it about its joint, `head` the rest about its own.
struct HeadLook {
    std::int32_t neck = -1, head = -1;
    float yaw = 0.0f, pitch = 0.0f;
    // The joints the turns are about: each bone's model-space matrix applied to its point (CharacterModel::key_neck_at,
    // key_head_at: an M2 bone's pivot; zero, its matrix's origin, for WLD and EQG bones).
    glm::vec3 neck_at{0.0f}, head_at{0.0f};
    // The neck bones kNeckShare is spread over evenly, `neck` and its parents (head_look_neck_chain): 1, or an EQG
    // HEAD_NECK chain's length (a dragon's five), so a long neck curves rather than bends behind the head.
    std::int32_t neck_chain = 1;
    bool active() const { return head >= 0 && (yaw != 0.0f || pitch != 0.0f); }
};

// A spawn's look from frame to frame (SpawnAnimation::look).
struct HeadLookState {
    float yaw = 0.0f, pitch = 0.0f;             // the turn now
    float yaw_speed = 0.0f, pitch_speed = 0.0f; // radians a second
    bool engaged = false;                       // following an aim (kReleaseYaw's hysteresis)
    // The model's bones, found once per model (find_head_look_bones), and its head joint as it stands (model space).
    const assets::CharacterModel* model = nullptr;
    std::int32_t neck = -1, head = -1;
    glm::vec3 neck_at{0.0f}, head_at{0.0f}; // HeadLook's
    std::int32_t neck_chain = 1;            // HeadLook's
    glm::vec3 head_rest{0.0f};
    std::uint32_t near_at = 0; // the player character an NPC looks at (head_near_at), 0 nobody
    // The last sight cast (head_look_in_sight): for whom, the seconds until the next, and whether it was clear.
    std::uint32_t sight_at = 0;
    float sight_wait = 0.0f;
    bool sight_clear = false;
};

// Whom spawn `id` looks at, 0 nobody:
//  - the player: their target;
//  - the player's target (an NPC or a player character): out of combat the player, whatever its own target; in
//    combat (Spawn::player_state 0x4 / 0x8) its own target when the target's target is known, else nobody;
//  - the player's pet: its target.
// Nobody looks at itself, a dead spawn looks at nobody, and an NPC at nobody invisible (HeadLookTargets::invisible).
std::uint32_t head_look_at(std::uint32_t id, const game::WorldState& world, const HeadLookTargets& targets);

// Whether the looker sees `at` (from `from` to `to`, eye to eye) by `targets.in_sight`, cast again every
// kSightEvery seconds of `dt` and at once for someone new; its last answer between. True without `in_sight`.
bool head_look_in_sight(HeadLookState& state, std::uint32_t at, const glm::vec3& from, const glm::vec3& to, float dt,
                        const HeadLookTargets& targets);

// Where a spawn's eyes are in the world (targeting's eye: ViewHeight above the feet); a dead one's body lying on the
// ground (kLyingEye of its ViewHeight above the feet).
glm::vec3 head_look_eye(const game::Spawn& s);

// Whether `id`'s look at `at` heeds no distance (kRange): the player and their target while it fights them (it is
// aggressive, Spawn::player_state 0x4 / 0x8, and its own target is the player, OP_TargetHoTT), each looking at the
// other, however far apart. The cone, the sight line and invisibility still hold.
bool head_look_unlimited(std::uint32_t id, std::uint32_t at, const game::WorldState& world,
                         const HeadLookTargets& targets);

// The living player characters of `world`, the player among them (HeadLookTargets::players).
std::vector<std::uint32_t> head_look_players(const game::WorldState& world);

// Whom NPC `id` looks at when it looks at nobody else, 0 nobody (kept in `state`): a living NPC that is not
// aggressive looks at the nearest player character within kNearRange and within kMaxYaw of `front` (its body's
// front in the world), and keeps looking while they stay within kNearKeep and kReleaseYaw. The player comes first:
// within reach, it turns to them from another player character, and goes back to the nearest one once they leave.
// Nobody invisible (`targets.invisible`) is looked at.
std::uint32_t head_near_at(HeadLookState& state, std::uint32_t id, const game::WorldState& world,
                           const glm::vec3& front, const HeadLookTargets& targets = {});

// The neck and head a model turns: its <code>HEHEAD_TRACK (Luclin's name, or <code>_HEHEAD_TRACK) or <code>HE_TRACK
// (the old world's), or an EQG model's HEAD_HEAD (HEAD_HEAD01, HEAD), and that bone's parent, which must be a neck
// bone (NE* past the code; NECK* on EQG); an M2 creature's from its key bones (CharacterModel::key_head). False for a
// model without the head bone, or one whose head hangs from something else (the chest, the pelvis).
bool find_head_look_bones(const assets::CharacterModel& model, std::int32_t& neck, std::int32_t& head);

// How many neck bones a turn spreads over from `neck` (find_head_look_bones'): on an EQG model whose neck is a
// HEAD_NECK bone, it and the HEAD_NECK bones below it (up to kMaxNeckChain); else 1.
std::int32_t head_look_neck_chain(const assets::CharacterModel& model, std::int32_t neck);

// Fills `state`'s bones for `model` when it changed; false when the model turns no head.
bool prepare_head_look(HeadLookState& state, const assets::CharacterModel& model);

// One frame: eases `state` toward `aim` (a direction in the model's space; none: ahead) over `dt` seconds. An aim
// outside the cone (kMaxYaw, kReleaseYaw once following) eases back ahead; within it, the turn is clamped to it.
void step_head_look(HeadLookState& state, const std::optional<glm::vec3>& aim, float dt);

// The pose's turn from `state` (nothing while its turn is ahead).
HeadLook head_look_pose(const HeadLookState& state);

// Turns `world` (model-space bone matrices, CharacterModel::compose's) by `look`: the neck bone alone and the head
// with every bone under it, each about its own joint. The neck's other children (a Luclin model's clavicles) keep
// their place, so the shoulders do not turn with the head; a jaw hung from the neck (JA*, the wolf's) or an EQG
// HEAD_* bone there (a horse's mane) turns with it.
void apply_head_look(const assets::CharacterModel& model, const HeadLook& look, std::vector<glm::mat4>& world);

} // namespace hailstone::render
