#pragma once

// Head tracking, Hailstone's own (look-only, display.head_tracking): a model whose head hangs from a neck (the Luclin
// player models, the old-world ones, the EQG ones and most creatures) turns its neck and head toward whom it looks at,
// within a cone, eased from frame to frame. The original turns no heads (RoF2's actors play their clips as they
// are); nothing here touches a game rule or a packet. docs/graphics.md "Head tracking".
//
// Who looks at whom comes from what the client knows: the player's target, the target's target (OP_TargetHoTT) and
// the pet's target (OP_PetHoTT). The server does not say whom other spawns are targeting, so an NPC that looks at
// nobody else looks at the player when they are close to it and in front of it (display.npc_looks).
//
// What it costs: those three are found by their ids. The NPCs near the player are found from the player's side, by one
// walk of the spawns every kNearEvery seconds (HeadLookNear), and every other spawn does nothing at all. What a model
// needs for it is found once and shared by its spawns (HeadLookRig).

#include <cstdint>
#include <functional>
#include <memory>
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
// An NPC looks at the player this near (eye to eye, world units), and keeps looking until they are further than
// kNearKeep, so a player standing at the edge does not flick it.
inline constexpr float kNearRange = 15.0f;
inline constexpr float kNearKeep = 18.0f;
// The NPCs near the player are looked for this often (seconds).
inline constexpr float kNearEvery = 0.1f;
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
    // The NPCs near the player, in id order (HeadLookNear::npcs); empty with display.npc_looks off.
    std::vector<std::uint32_t> near_npcs;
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

// What head tracking needs of a model, the same for every spawn drawn with it (head_look_rig).
struct HeadLookRig {
    std::int32_t neck = -1, head = -1;      // find_head_look_bones; -1: the model turns no head
    glm::vec3 neck_at{0.0f}, head_at{0.0f}; // HeadLook's
    std::int32_t neck_chain = 1;            // HeadLook's
    glm::vec3 head_rest{0.0f};              // the head joint as the model stands (model space)
    std::vector<std::uint32_t> turned;      // the bones that turn with the head (head_look_turned_bones)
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
    // The model's, for its `turned` bones; null: apply_head_look finds them. Shared, as a pose may outlive the spawn's
    // state.
    std::shared_ptr<const HeadLookRig> rig{};
    bool active() const { return head >= 0 && (yaw != 0.0f || pitch != 0.0f); }
};

// A spawn's look from frame to frame (SpawnAnimation::look).
struct HeadLookState {
    float yaw = 0.0f, pitch = 0.0f;             // the turn now
    float yaw_speed = 0.0f, pitch_speed = 0.0f; // radians a second
    bool engaged = false;                       // following an aim (kReleaseYaw's hysteresis)
    // The model it was prepared for, and as what (prepare_head_look): its serial, CharacterModel::clip_revision and
    // whether the animation packs were on, which decide the clip it stands in.
    const assets::CharacterModel* model = nullptr;
    std::uint64_t model_serial = 0;
    std::uint32_t clip_revision = 0;
    bool packs = false;
    std::shared_ptr<const HeadLookRig> rig;
    // The rig's.
    std::int32_t neck = -1, head = -1;
    glm::vec3 neck_at{0.0f}, head_at{0.0f}; // HeadLook's
    std::int32_t neck_chain = 1;            // HeadLook's
    glm::vec3 head_rest{0.0f};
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
// `first_wait`: the seconds from someone new's first cast to the second (head_look_first_wait).
bool head_look_in_sight(HeadLookState& state, std::uint32_t at, const glm::vec3& from, const glm::vec3& to, float dt,
                        const HeadLookTargets& targets, float first_wait = head_look_limits::kSightEvery);

// A first wait that differs from spawn to spawn, so the NPCs that took up the player in one frame do not all cast again
// in the same ones.
float head_look_first_wait(std::uint32_t id);

// Whether `aim` (a direction in the model's space) is within the cone `state` follows: kMaxYaw, kReleaseYaw once
// following.
bool head_look_in_cone(const HeadLookState& state, const glm::vec3& aim);

// Whether the head is ahead and at rest: with nobody to look at there is nothing to step.
bool head_look_idle(const HeadLookState& state);

// Where a spawn's eyes are in the world (targeting's eye: ViewHeight above the feet); a dead one's body lying on the
// ground (kLyingEye of its ViewHeight above the feet).
glm::vec3 head_look_eye(const game::Spawn& s);

// Whether `id`'s look at `at` heeds no distance (kRange): the player and their target while it fights them (it is
// aggressive, Spawn::player_state 0x4 / 0x8, and its own target is the player, OP_TargetHoTT), each looking at the
// other, however far apart. The cone, the sight line and invisibility still hold.
bool head_look_unlimited(std::uint32_t id, std::uint32_t at, const game::WorldState& world,
                         const HeadLookTargets& targets);

// The NPCs near the player, looked for from the player's side: one walk of the spawns every kNearEvery seconds rather
// than a search by each NPC each frame. A living NPC that is not aggressive is taken up within kNearRange of the player
// (eye to eye) and kept within kNearKeep. None while the player is dead, gone or invisible. Which way an NPC faces is
// the cone's to say (head_look_in_cone), each frame.
class HeadLookNear {
public:
    // One frame of `dt` seconds; `invisible` as HeadLookTargets::invisible, asked of the player alone and only when an
    // NPC is near.
    void update(const game::WorldState& world, float dt, const std::function<bool(std::uint32_t id)>& invisible);
    void clear();
    const std::vector<std::uint32_t>& npcs() const { return npcs_; } // in id order

private:
    std::vector<std::uint32_t> npcs_, last_;
    float wait_ = 0.0f;
};

// Whom NPC `id` looks at when it looks at nobody else: the player while it is near them (HeadLookTargets::near_npcs),
// else 0. Nobody once it, or the player, is dead or it turns aggressive, at once.
std::uint32_t head_near_at(std::uint32_t id, const game::WorldState& world, const HeadLookTargets& targets);

// The model's rig, made once and shared while any spawn uses it. The frame's thread.
std::shared_ptr<const HeadLookRig> head_look_rig(const assets::CharacterModel& model);

// The bones that turn with `head`: itself, every bone under it, and what hangs beside it from `neck` but is the head's (a
// jaw, a mane), each with the bones under it; in index order.
std::vector<std::uint32_t> head_look_turned_bones(const assets::CharacterModel& model, std::int32_t neck,
                                                  std::int32_t head);

// The neck and head a model turns: its <code>HEHEAD_TRACK (Luclin's name, or <code>_HEHEAD_TRACK) or <code>HE_TRACK
// (the old world's), or an EQG model's HEAD_HEAD (HEAD_HEAD01, HEAD), and that bone's parent, which must be a neck
// bone (NE* past the code; NECK* on EQG); an M2 creature's from its key bones (CharacterModel::key_head). False for a
// model without the head bone, or one whose head hangs from something else (the chest, the pelvis).
bool find_head_look_bones(const assets::CharacterModel& model, std::int32_t& neck, std::int32_t& head);

// How many neck bones a turn spreads over from `neck` (find_head_look_bones'): on an EQG model whose neck is a
// HEAD_NECK bone, it and the HEAD_NECK bones below it (up to kMaxNeckChain); else 1.
std::int32_t head_look_neck_chain(const assets::CharacterModel& model, std::int32_t neck);

// Fills `state`'s bones for `model` when it, or the clips it stands in, changed (another model starts from ahead; the
// same one keeps its turn); false when the model turns no head.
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
