#include "render/head_look.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "assets/character.h"
#include "core/ascii_case.h"
#include "game/world_state.h"
#include "render/corpse_pose.h"

namespace hailstone::render {
namespace {

namespace lim = head_look_limits;

// Spawn::player_state's aggressive flags (+0x14c 0x4 / 0x8, as spawn_pack_state reads them).
constexpr std::uint32_t kAggressive = 0xcu;

const game::Spawn* find_spawn(const game::WorldState& world, std::uint32_t id) {
    if (!id) return nullptr;
    const auto it = world.spawns.find(id);
    return it == world.spawns.end() ? nullptr : &it->second;
}

bool alive(const game::Spawn& s) { return !spawn_dead(s.is_corpse, s.stand_state); }

// A critically damped spring (the closed form of Game Programming Gems 4's SmoothCD), its speed capped.
void ease(float& x, float& speed, float target, float dt) {
    const float omega = 2.0f / lim::kSmoothSeconds;
    const float f = omega * dt;
    const float e = 1.0f / (1.0f + f + 0.48f * f * f + 0.235f * f * f * f);
    const float change = x - target;
    const float temp = (speed + omega * change) * dt;
    const float before = x;
    speed = (speed - omega * temp) * e;
    x = target + (change + temp) * e;
    const float most = lim::kMaxSpeed * dt;
    if (std::abs(x - before) > most) {
        x = before + std::copysign(most, x - before);
        speed = std::copysign(lim::kMaxSpeed, x - before);
    }
}

// How far round from the body's front (horizontal) `to` is, radians.
float round_from(const glm::vec3& front, const glm::vec3& to) {
    const glm::vec2 f(front), t(to);
    if (glm::dot(f, f) < 1e-12f || glm::dot(t, t) < 1e-12f) return 0.0f;
    return std::abs(std::atan2(f.x * t.y - f.y * t.x, glm::dot(f, t)));
}

// A bone's name past the model's code (and the underscore some rigs put after it: TRT_NENECK_TRACK), without its
// _TRACK.
std::string_view tag_of(std::string_view name) {
    if (name.size() > 3) name.remove_prefix(3);
    if (name.starts_with('_')) name.remove_prefix(1);
    if (name.ends_with("_TRACK")) name.remove_suffix(6);
    return name;
}

// An EQG model's head bone: HEAD_HEAD (most rigs), HEAD_HEAD01 (HYC, KNG, MKG), or HEAD alone (GBM, MBE, PGM).
// EQG bone names carry no model code.
bool eqg_head(std::string_view name) {
    if (iequals(name, "HEAD")) return true;
    if (!istarts_with(name, "HEAD_HEAD")) return false;
    name.remove_prefix(9);
    return std::all_of(name.begin(), name.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// A child of the neck beside the head that is the head's: a WLD jaw (JA*, the wolf's), an EQG HEAD_* bone (HRS's
// HEAD_PTAIL_TOP, KNG's HEAD_HAIR01).
bool part_of_head(const assets::CharacterModel& model, std::string_view name) {
    if (model.eqg) return istarts_with(name, "HEAD_") && !istarts_with(name, "HEAD_NECK");
    return tag_of(name).starts_with("JA");
}

// Turns `m` by `r` about the point `pivot` (all in the model's space).
glm::mat4 about(const glm::mat4& m, const glm::quat& r, const glm::vec3& pivot) {
    const glm::mat4 turn = glm::translate(glm::mat4(1.0f), pivot) * glm::mat4_cast(r) *
                           glm::translate(glm::mat4(1.0f), -pivot);
    return turn * m;
}

} // namespace

std::uint32_t head_look_at(std::uint32_t id, const game::WorldState& world, const HeadLookTargets& targets) {
    const game::Spawn* self = find_spawn(world, id);
    if (!self || !alive(*self)) return 0;
    std::uint32_t at = 0;
    if (id == world.player_id) {
        at = world.target_id;
    } else if (id == world.target_id) {
        // The player's target, NPC or player character: out of combat it looks at the player who targets it, its own
        // target or not; in combat at whom it fights, as the server says (0 not known yet: ahead).
        at = (self->player_state & kAggressive) ? targets.target_of_target : world.player_id;
    } else if (id == targets.pet && targets.pet_target) {
        at = targets.pet_target;
    }
    if (at == id || !find_spawn(world, at)) return 0;
    if (self->is_npc && targets.invisible && targets.invisible(at)) return 0;
    return at;
}

bool head_look_in_sight(HeadLookState& st, std::uint32_t at, const glm::vec3& from, const glm::vec3& to, float dt,
                        const HeadLookTargets& targets) {
    if (!targets.in_sight) return true;
    st.sight_wait -= dt;
    if (at != st.sight_at || st.sight_wait <= 0.0f) {
        st.sight_at = at;
        st.sight_wait = lim::kSightEvery;
        st.sight_clear = targets.in_sight(from, to);
    }
    return st.sight_clear;
}

glm::vec3 head_look_eye(const game::Spawn& s) {
    const glm::vec3 at = s.display_valid ? s.display_position : s.position;
    // A dead spawn lies on the ground: its body, a little above its feet, not where its eyes were standing (its z is
    // still the standing one's, AvatarHeight above the feet), so a look at a corpse goes down to it.
    const float eye = alive(s) ? s.heights.view_height : head_look_limits::kLyingEye * s.heights.view_height;
    return at + glm::vec3(0.0f, 0.0f, eye - s.heights.avatar_height + s.debug_model_rise);
}

bool head_look_unlimited(std::uint32_t id, std::uint32_t at, const game::WorldState& world,
                         const HeadLookTargets& targets) {
    const std::uint32_t player = world.player_id, target = world.target_id;
    if (!player || !target || targets.target_of_target != player) return false;
    if (!((id == player && at == target) || (id == target && at == player))) return false;
    const game::Spawn* foe = find_spawn(world, target);
    return foe && (foe->player_state & kAggressive) != 0;
}

std::vector<std::uint32_t> head_look_players(const game::WorldState& world) {
    std::vector<std::uint32_t> ids;
    for (const auto& [id, s] : world.spawns)
        if (!s.is_npc && alive(s)) ids.push_back(id);
    return ids;
}

std::uint32_t head_near_at(HeadLookState& st, std::uint32_t id, const game::WorldState& world,
                           const glm::vec3& front, const HeadLookTargets& targets) {
    const game::Spawn* self = find_spawn(world, id);
    if (!self || !self->is_npc || !alive(*self) || (self->player_state & kAggressive)) return st.near_at = 0;
    const glm::vec3 eye = head_look_eye(*self);
    // Whether player character `pc` is in reach: kNearRange and kMaxYaw to be taken up, kNearKeep and kReleaseYaw
    // to be kept.
    const auto reaches = [&](std::uint32_t pc, bool keeping) {
        const game::Spawn* at = find_spawn(world, pc);
        if (!at || at->is_npc || !alive(*at) || pc == id || (targets.invisible && targets.invisible(pc))) return false;
        const glm::vec3 to = head_look_eye(*at) - eye;
        return glm::length(to) <= (keeping ? lim::kNearKeep : lim::kNearRange) &&
               round_from(front, to) <= (keeping ? lim::kReleaseYaw : lim::kMaxYaw);
    };
    // The player first: an NPC looking at another player character turns to the player who comes near, and once
    // they go back to the nearest one left.
    if (reaches(world.player_id, st.near_at == world.player_id)) return st.near_at = world.player_id;
    if (st.near_at) {
        if (st.near_at != world.player_id && reaches(st.near_at, true)) return st.near_at;
        st.near_at = 0;
    }
    // The nearest player character in front, within reach.
    float best = lim::kNearRange;
    const auto consider = [&](std::uint32_t other_id, const game::Spawn& other) {
        if (other_id == id || other.is_npc || !alive(other)) return;
        const glm::vec3 to = head_look_eye(other) - eye;
        const float d = glm::length(to);
        if (d > best || round_from(front, to) > lim::kMaxYaw) return;
        if (targets.invisible && targets.invisible(other_id)) return;
        best = d;
        st.near_at = other_id;
    };
    if (targets.players) {
        for (const std::uint32_t other_id : *targets.players)
            if (const game::Spawn* other = find_spawn(world, other_id)) consider(other_id, *other);
    } else {
        for (const auto& [other_id, other] : world.spawns) consider(other_id, other);
    }
    return st.near_at;
}

bool find_head_look_bones(const assets::CharacterModel& model, std::int32_t& neck, std::int32_t& head) {
    neck = head = -1;
    // An M2 creature's bones (CHEST_M2_<n>) name no head: its key bones gave them (assets::m2_head_look_bones).
    if (model.key_head >= 0) {
        if (static_cast<std::size_t>(model.key_head) >= model.parents.size() || model.key_neck < 0 ||
            static_cast<std::size_t>(model.key_neck) >= model.parents.size())
            return false;
        neck = model.key_neck;
        head = model.key_head;
        return true;
    }
    if (!model.live_bones.empty()) return false;
    int h = -1;
    if (model.eqg) {
        for (std::size_t b = 0; b < model.bone_names.size() && h < 0; ++b)
            if (eqg_head(model.bone_names[b])) h = static_cast<int>(b);
    } else {
        // Luclin's names (and the creatures that share them, the skeletons'), with an underscore after the code
        // (TRT_HEHEAD_TRACK: Terris Thule's, DPM's, HPM's ...), then the old-world ones.
        h = model.find_bone("HEHEAD_TRACK");
        if (h < 0) h = model.find_bone("_HEHEAD_TRACK");
        if (h < 0) h = model.find_bone("HE_TRACK");
    }
    if (h < 0 || static_cast<std::size_t>(h) >= model.parents.size()) return false;
    const std::int32_t parent = model.parents[static_cast<std::size_t>(h)];
    if (parent < 0 || static_cast<std::size_t>(parent) >= model.bone_names.size()) return false;
    // A neck bone: NECK_NECK, NECK_NECK01, NECK01 (EQG); past the model's code NENECK (Luclin), NENECK02 (the
    // froglok's second neck bone), NE, NE2, NE20 (the old-world rigs). A head on the chest or the pelvis (a spider's,
    // a fish's, a dragon's HEAD_NECK chain) is its body's front: it does not turn.
    const std::string_view neck_name = model.bone_names[static_cast<std::size_t>(parent)];
    // On EQG also HEAD_NECK, HEAD_NECK05: the last of a HEAD_NECK chain on the chest (a dragon's, a bat's;
    // head_look_neck_chain).
    if (model.eqg ? !istarts_with(neck_name, "NECK") && !istarts_with(neck_name, "HEAD_NECK")
                  : !tag_of(neck_name).starts_with("NE"))
        return false;
    neck = parent;
    head = h;
    return true;
}

std::int32_t head_look_neck_chain(const assets::CharacterModel& model, std::int32_t neck) {
    const auto name = [&](std::int32_t b) -> std::string_view {
        if (b < 0 || static_cast<std::size_t>(b) >= model.bone_names.size()) return {};
        return model.bone_names[static_cast<std::size_t>(b)];
    };
    if (!model.eqg || !istarts_with(name(neck), "HEAD_NECK")) return 1;
    std::int32_t count = 1;
    for (std::int32_t at = model.parents[static_cast<std::size_t>(neck)];
         count < head_look_limits::kMaxNeckChain && istarts_with(name(at), "HEAD_NECK");
         at = model.parents[static_cast<std::size_t>(at)])
        ++count;
    return count;
}

bool prepare_head_look(HeadLookState& st, const assets::CharacterModel& model) {
    if (st.model != &model) {
        st = {};
        st.model = &model;
        if (find_head_look_bones(model, st.neck, st.head)) {
            if (st.neck >= 0) st.neck_chain = head_look_neck_chain(model, st.neck);
            if (model.key_head >= 0) {
                st.neck_at = model.key_neck_at;
                st.head_at = model.key_head_at;
            }
            // The head joint as the model stands (P01, else O01, else its rest pose): an EQG model's rest pose need not
            // stand at all (AHF's lies on its side, sunk to its middle, until its clips stand it up), and a head
            // placed by it aims at the wrong height.
            if (model.clip("P01") || model.clip("O01") || model.clips.contains("")) {
                std::vector<assets::BonePose> local;
                std::vector<glm::mat4> world;
                model.sample_local(model.first_clip({"P01", "O01"}), 0.0f, true, local);
                model.compose(local, world);
                if (static_cast<std::size_t>(st.head) < world.size())
                    st.head_rest = glm::vec3(world[static_cast<std::size_t>(st.head)] * glm::vec4(st.head_at, 1.0f));
            }
        }
    }
    return st.head >= 0;
}

void step_head_look(HeadLookState& st, const std::optional<glm::vec3>& aim, float dt) {
    float want_yaw = 0.0f, want_pitch = 0.0f;
    if (aim && glm::dot(*aim, *aim) > 1e-8f) {
        const float yaw = std::atan2(aim->y, aim->x);
        const float pitch = std::atan2(aim->z, std::hypot(aim->x, aim->y));
        st.engaged = std::abs(yaw) <= (st.engaged ? lim::kReleaseYaw : lim::kMaxYaw);
        if (st.engaged) {
            want_yaw = std::clamp(yaw, -lim::kMaxYaw, lim::kMaxYaw);
            want_pitch = std::clamp(pitch, -lim::kMaxPitchDown, lim::kMaxPitchUp);
        }
    } else {
        st.engaged = false;
    }
    if (dt <= 0.0f) return;
    ease(st.yaw, st.yaw_speed, want_yaw, dt);
    ease(st.pitch, st.pitch_speed, want_pitch, dt);
    // Back ahead and at rest: exactly none, so the pose is the clip's own again.
    constexpr float kSettled = 1e-4f;
    if (!st.engaged && std::abs(st.yaw) < kSettled && std::abs(st.pitch) < kSettled &&
        std::abs(st.yaw_speed) < kSettled && std::abs(st.pitch_speed) < kSettled)
        st.yaw = st.pitch = st.yaw_speed = st.pitch_speed = 0.0f;
}

HeadLook head_look_pose(const HeadLookState& st) {
    HeadLook look;
    if (st.head < 0 || (st.yaw == 0.0f && st.pitch == 0.0f)) return look;
    look.neck = st.neck;
    look.head = st.head;
    look.neck_at = st.neck_at;
    look.head_at = st.head_at;
    look.neck_chain = st.neck_chain;
    look.yaw = st.yaw;
    look.pitch = st.pitch;
    return look;
}

void apply_head_look(const assets::CharacterModel& model, const HeadLook& look, std::vector<glm::mat4>& world) {
    if (!look.active()) return;
    const std::size_t n = std::min(world.size(), model.parents.size());
    const auto head = static_cast<std::size_t>(look.head);
    if (head >= n) return;
    // The head and every bone under it (CharacterModel::order lists parents before children).
    thread_local std::vector<std::uint8_t> under;
    under.assign(n, 0);
    under[head] = 1;
    // A jaw or a mane hung from the neck beside the head (part_of_head) is the head's too; the neck's other children
    // (the clavicles) are not.
    if (look.neck >= 0 && static_cast<std::size_t>(look.neck) < n)
        for (std::size_t b = 0; b < n; ++b)
            if (model.parents[b] == look.neck && b < model.bone_names.size() &&
                part_of_head(model, model.bone_names[b]))
                under[b] = 1;
    for (const auto b : model.order)
        if (b < n && b != head && model.parents[b] >= 0 && static_cast<std::size_t>(model.parents[b]) < n &&
            under[static_cast<std::size_t>(model.parents[b])])
            under[b] = 1;

    // Pitch about the side axis (+Y; turning +X up is a negative turn about it), then yaw about +Z.
    const glm::quat turn = glm::angleAxis(look.yaw, glm::vec3(0.0f, 0.0f, 1.0f)) *
                           glm::angleAxis(-look.pitch, glm::vec3(0.0f, 1.0f, 0.0f));
    glm::quat head_turn = turn;
    if (look.neck >= 0 && static_cast<std::size_t>(look.neck) < n) {
        // The neck bones from the base of a chain (HeadLook::neck_chain) up to the head's parent.
        std::array<std::size_t, head_look_limits::kMaxNeckChain> chain{};
        std::size_t count = 0;
        for (std::int32_t at = look.neck; at >= 0 && static_cast<std::size_t>(at) < n &&
                                          count < static_cast<std::size_t>(std::max(look.neck_chain, 1)) &&
                                          count < chain.size();
             at = model.parents[static_cast<std::size_t>(at)])
            chain[count++] = static_cast<std::size_t>(at);
        std::reverse(chain.begin(), chain.begin() + static_cast<std::ptrdiff_t>(count));
        // The neck's share spread evenly over them, each about its own joint, base first, carrying the ones above
        // it and the head; the last's joint is HeadLook::neck_at (an M2 neck's pivot).
        const glm::quat identity(1.0f, 0.0f, 0.0f, 0.0f);
        const glm::quat each = glm::slerp(identity, turn, head_look_limits::kNeckShare / static_cast<float>(count));
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t bone = chain[i];
            const glm::vec3 at = i + 1 == count ? look.neck_at : glm::vec3(0.0f);
            const glm::vec3 pivot(world[bone] * glm::vec4(at, 1.0f));
            for (std::size_t j = i; j < count; ++j) world[chain[j]] = about(world[chain[j]], each, pivot);
            for (std::size_t b = 0; b < n; ++b)
                if (under[b]) world[b] = about(world[b], each, pivot);
        }
        // The head takes the rest, so the whole turn is `turn`.
        head_turn = turn * glm::inverse(glm::slerp(identity, turn, head_look_limits::kNeckShare));
    }
    const glm::vec3 pivot(world[head] * glm::vec4(look.head_at, 1.0f));
    for (std::size_t b = 0; b < n; ++b)
        if (under[b]) world[b] = about(world[b], head_turn, pivot);
}

} // namespace hailstone::render
