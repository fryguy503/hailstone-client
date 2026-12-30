// Classic character models: WLD skeleton + skinned mesh + animation clips.
//
// The clip assembly (clip codes found by bone-track name, clips borrowed
// from an animation donor only when the model has no track of its own for
// that clip, per-bone fallback to the rest pose, 100 ms default frame time)
// and the rigid per-vertex bone binding follow OpenEQ
// crates/openeq-assets/src/character.rs (MIT OR Apache-2.0); see
// THIRD_PARTY.md. The archive load order follows the original client's
// start-up loads.

#include "assets/character.h"

#include "assets/animation_packs.h"
#include "platform/process.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <unordered_set>
#include <utility>

#include "assets/eqg_character.h"
#include "assets/actor_model_hooks.h"
#include "assets/item_model_hooks.h"
#include "assets/mesh_tangents.h"
#include "assets/wld_particles.h"
#include "core/game_dir.h"
#include "core/native_world.h"
#include "core/ini_file.h"
#include "core/msvc_atoi.h"
#include "core/log.h"
#include "core/profile.h"
#include "core/worker_pool.h"
#include "game/appearance_data.h"
#include "game/race_models.h"

namespace hailstone::assets {

float clip_time_ms(const AnimationClip& clip, float seconds, bool loop) {
    const float length = static_cast<float>(clip.length_ms());
    float ms = std::isfinite(seconds) ? seconds * AnimationClip::kMsPerSecond : 0.0f;
    if (loop && length > 0.0f) ms = std::fmod(ms, length);
    return std::clamp(ms, 0.0f, length);
}

std::uint32_t clip_source_time_ms(const AnimationClip& clip, float seconds, bool loop) {
    const float ms = clip_time_ms(clip, seconds, loop);
    const float at = clip.source_backwards ? static_cast<float>(clip.length_ms()) - ms : ms;
    return static_cast<std::uint32_t>(std::max(0.0f, at));
}

std::optional<SequenceBlend> clip_blend_from(const AnimationClip* previous, float seconds, bool loop, float weight) {
    if (!previous || previous->source_sequence < 0 || !(weight < 1.0f)) return std::nullopt;
    return SequenceBlend{static_cast<std::size_t>(previous->source_sequence),
                         clip_source_time_ms(*previous, seconds, loop), 1.0f - std::max(0.0f, weight)};
}

BonePose hand_grip_pose(const glm::vec3& at, const HandGrip& grip) {
    BonePose p;
    p.translation = at + grip.offset;
    p.rotation = glm::angleAxis(glm::radians(grip.turn), glm::vec3(0, 0, 1)) *
                 glm::angleAxis(glm::radians(grip.tilt), glm::vec3(0, 1, 0)) *
                 glm::angleAxis(glm::radians(grip.roll), glm::vec3(1, 0, 0));
    return p;
}

std::string hand_grips_code(const HandGrips& grips) {
    if (grips == HandGrips{}) return {};
    // The grips' numbers as text, hashed (FNV-1a): the same grips give the same code on every run.
    std::string text;
    for (const HandGrip& g : grips)
        for (const float v : {g.turn, g.tilt, g.roll, g.offset.x, g.offset.y, g.offset.z}) {
            char s[32];
            std::snprintf(s, sizeof s, "%g;", static_cast<double>(v));
            text += s;
        }
    std::uint32_t hash = 2166136261u;
    for (const char ch : text) hash = (hash ^ static_cast<unsigned char>(ch)) * 16777619u;
    return "G" + std::to_string(hash);
}

CharacterModel with_grips(const CharacterModel& model, const HandGrips& grips) {
    CharacterModel m = model;
    if (std::all_of(m.grip_bones.begin(), m.grip_bones.end(), [](std::int32_t b) { return b < 0; })) return m;
    // Its code: the grip part swapped, so a mesh dressed for the old grips is not taken for it.
    const std::string old = hand_grips_code(m.grips);
    if (!old.empty() && m.code.ends_with(old)) m.code.resize(m.code.size() - old.size());
    m.code += hand_grips_code(grips);
    m.grips = grips;
    for (std::size_t i = 0; i < grips.size(); ++i) {
        if (m.grip_bones[i] < 0) continue;
        const auto b = static_cast<std::size_t>(m.grip_bones[i]);
        const BonePose pose = hand_grip_pose(m.grip_places[i], grips[i]);
        for (auto& [code, clip] : m.clips)
            if (b < clip.tracks.size()) clip.tracks[b] = AnimationTrack{pose};
    }
    return m;
}

std::uint64_t MeshSerial::next() noexcept {
    static std::atomic<std::uint64_t> counter{0};
    return counter.fetch_add(1, std::memory_order_relaxed) + 1;
}

namespace {

std::string upper(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string trim(std::string_view s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

std::vector<std::string> split(std::string_view line, char sep) {
    std::vector<std::string> out;
    std::size_t start = 0;
    for (;;) {
        std::size_t p = line.find(sep, start);
        out.push_back(trim(line.substr(start, p == std::string_view::npos ? std::string_view::npos : p - start)));
        if (p == std::string_view::npos) break;
        start = p + 1;
    }
    return out;
}

std::vector<std::string> text_lines(const std::vector<std::byte>& data) {
    std::string text(reinterpret_cast<const char*>(data.data()), data.size());
    std::vector<std::string> lines;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
    }
    return lines;
}

// "globalhum_chr.s3d" / "globalhum_chr2.s3d": a Luclin player-model archive.
// globalpcfroglok_chr.s3d holds the player Froglok, built the same way
// (attachment points, "<code><part><material><variant>1_MDF" materials).
bool is_luclin_archive(std::string_view label) {
    auto slash = label.find_last_of("/\\");
    if (slash != std::string_view::npos) label = label.substr(slash + 1);
    if (label == "globalpcfroglok_chr.s3d") return true;
    return label.size() >= 17 && label.starts_with("global") &&
           (label.substr(9) == "_chr.s3d" || label.substr(9) == "_chr2.s3d") &&
           std::all_of(label.begin() + 6, label.begin() + 9, [](char c) { return std::isalpha(static_cast<unsigned char>(c)); });
}

// A clip code: a letter and two digits (C01, L02, P01 ...).
bool is_clip_code(std::string_view s) {
    return s.size() >= 3 && std::isupper(static_cast<unsigned char>(s[0])) &&
           std::isdigit(static_cast<unsigned char>(s[1])) && std::isdigit(static_cast<unsigned char>(s[2]));
}

BonePose to_pose(const wld::TrackFrame& f) {
    BonePose p;
    glm::quat q = f.rotation;
    float len = glm::length(q);
    p.rotation = std::isfinite(len) && len > 1e-6f ? q / len : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    p.translation = f.translation;
    p.scale = glm::vec3(std::isfinite(f.scale) ? f.scale : 1.0f);
    return p;
}

glm::mat4 pose_matrix(const BonePose& p) {
    glm::mat4 r = glm::mat4_cast(p.rotation);
    r[0] *= p.scale.x;
    r[1] *= p.scale.y;
    r[2] *= p.scale.z;
    r[3] = glm::vec4(p.translation, 1.0f);
    return r;
}

BonePose blend(const BonePose& a, const BonePose& b, float t) {
    BonePose p;
    p.rotation = glm::normalize(glm::slerp(a.rotation, b.rotation, t));
    p.translation = glm::mix(a.translation, b.translation, t);
    p.scale = glm::mix(a.scale, b.scale, t);
    return p;
}

// The original player models have no mounted clip. Pose their leg chains once in saddle space (+X forward,
// +Z up), keeping the character's original joint lengths and leaving the upper body free to animate.
void make_classic_riding_clip(CharacterModel& model) {
    if (model.luclin || model.tunic_point || model.clip("P09")) return;

    struct Leg {
        int thigh, calf, foot, toe;
        float outward;
    };
    const int pelvis = model.find_bone("PE_TRACK");
    const std::array legs{
        Leg{model.find_bone("TH_R_TRACK"), model.find_bone("CA_R_TRACK"), model.find_bone("BO_R_TRACK"),
            model.find_bone("TO_R_TRACK"), -1.0f},
        Leg{model.find_bone("TH_L_TRACK"), model.find_bone("CA_L_TRACK"), model.find_bone("BO_L_TRACK"),
            model.find_bone("TO_L_TRACK"), 1.0f},
    };
    if (pelvis < 0 || model.parents[pelvis] < 0) return;
    for (const auto& leg : legs)
        if (leg.thigh < 0 || leg.calf < 0 || leg.foot < 0 || model.parents[leg.thigh] != pelvis ||
            model.parents[leg.calf] != leg.thigh || model.parents[leg.foot] != leg.calf) return;

    std::vector<BonePose> local;
    std::vector<glm::mat4> pose;
    model.sample_local(model.first_clip({"P01"}), 0.0f, false, local);
    model.compose(local, pose);
    // The horse's rider bone is the saddle, so lower the hips from the standing pose to just above the saddle.
    constexpr glm::vec3 kHipsInSaddle{0.0f, 0.0f, 0.3f};
    local[pelvis].translation = glm::vec3(glm::inverse(pose[model.parents[pelvis]]) * glm::vec4(kHipsInSaddle, 1.0f));
    model.compose(local, pose);

    auto aim = [&](int bone, int child, glm::vec3 direction) {
        const auto from_model = glm::inverse(glm::mat3(pose[model.parents[bone]]));
        const auto current = from_model * glm::vec3(pose[child][3] - pose[bone][3]);
        if (glm::length(current) < 1e-4f) return;
        const glm::quat turn(glm::normalize(current), glm::normalize(from_model * direction));
        local[bone].rotation = glm::normalize(turn * local[bone].rotation);
        model.compose(local, pose);
    };
    for (const auto& leg : legs) {
        aim(leg.thigh, leg.calf, {0.78f, 0.50f * leg.outward, -0.48f});
        aim(leg.calf, leg.foot, {-0.12f, 0.08f * leg.outward, -1.0f});
        if (leg.toe >= 0 && model.parents[leg.toe] == leg.foot)
            aim(leg.foot, leg.toe, {1.0f, 0.06f * leg.outward, -0.12f});
    }
    AnimationClip clip;
    clip.tracks.reserve(local.size());
    for (const auto& bone : local) clip.tracks.push_back({bone});
    model.classic_riding_pose = std::move(clip);
}

} // namespace

// ---------------------------------------------------------------------------
// CharacterModel

namespace {
// `name` in the model's clips, or, while the packs are switched off, the model's own clip a pack replaced (null
// when it had none). `found`: whether the name is the model's at all.
const AnimationClip* stored_clip(const CharacterModel& m, std::string_view name, bool& found) {
    if (!m.pack_originals.empty() && !animation_packs_enabled())
        if (const auto o = m.pack_originals.find(name); o != m.pack_originals.end()) {
            found = o->second.has_value();
            return found ? &*o->second : nullptr;
        }
    const auto it = m.clips.find(name);
    found = it != m.clips.end();
    return found ? &it->second : nullptr;
}
} // namespace

const AnimationClip* CharacterModel::clip(std::string_view c) const {
    bool found = false;
    const AnimationClip* a = stored_clip(*this, c, found);
    if (!found)
        if (auto alias = clip_aliases.find(c); alias != clip_aliases.end()) a = stored_clip(*this, alias->second, found);
    return a;
}

const AnimationClip* CharacterModel::clip(std::string_view c, bool holding) const {
    if (holding)
        if (auto a = held_aliases.find(c); a != held_aliases.end()) {
            bool found = false;
            if (const AnimationClip* held = stored_clip(*this, a->second, found)) return held;
        }
    return clip(c);
}

const AnimationClip* CharacterModel::own_clip(std::string_view c, bool holding) const {
    // `name` before any pack replaced it: pack_originals keeps the model's clip of each code a pack gave (none when it
    // had none), and every other name is still the model's own.
    auto own = [this](std::string_view name, bool& found) -> const AnimationClip* {
        if (const auto o = pack_originals.find(name); o != pack_originals.end()) {
            found = o->second.has_value();
            return found ? &*o->second : nullptr;
        }
        const auto it = clips.find(name);
        found = it != clips.end();
        return found ? &it->second : nullptr;
    };
    bool found = false;
    if (holding)
        if (const auto a = held_aliases.find(c); a != held_aliases.end())
            if (const AnimationClip* held = own(a->second, found)) return held;
    const AnimationClip* a = own(c, found);
    if (!found)
        if (const auto alias = clip_aliases.find(c); alias != clip_aliases.end()) a = own(alias->second, found);
    return a;
}

namespace {
// A pack's `game:<code>` (a rule's target or a set's pick): the copy with the pack's [clip game:<code>] settings
// apply_animation_packs made, its held take's when holding, else the model's own clip of the code (own_clip: not a
// pack's clip of the same code).
const AnimationClip* pack_game_clip(const CharacterModel& m, std::string_view name, bool holding) {
    const std::string_view own = name.substr(kPackGamePrefix.size());
    if (holding)
        if (const auto held = m.held_aliases.find(own); held != m.held_aliases.end())
            if (const auto it = m.clips.find(std::string(kPackGamePrefix) + held->second); it != m.clips.end())
                return &it->second;
    if (const auto it = m.clips.find(name); it != m.clips.end()) return &it->second;
    return m.own_clip(own, holding);
}
} // namespace

const AnimationClip* CharacterModel::clip(std::string_view c, bool holding, const PackState& state) const {
    // /debug_anipack off: the slots play the model's own clips, as without a pack
    if (!pack_rules.empty() && !animation_packs_enabled()) return clip(c, holding);
    if (const auto rules = pack_rules.find(c); rules != pack_rules.end())
        for (const PackRule& r : rules->second) {
            if (!(r.styles & state.style) || (r.combat_only && !state.combat)) continue;
            if (!r.classes.empty() && std::find(r.classes.begin(), r.classes.end(), state.class_id) == r.classes.end())
                continue;
            if (r.weapons && (!state.weapons_known || (state.weapons & ~r.weapons) != 0)) continue;
            std::string_view name = r.clip;
            if (name.starts_with(kPackSetPrefix)) {
                const auto set = pack_sets.find(name.substr(kPackSetPrefix.size()));
                if (set == pack_sets.end() || set->second.single.empty()) break;
                const std::string* chosen = state.chooser ? state.chooser->choose(c, set->second) : nullptr;
                name = chosen ? std::string_view(*chosen) : std::string_view(set->second.single.front());
            }
            if (name.starts_with(kPackGamePrefix)) return pack_game_clip(*this, name, holding);
            if (const auto it = clips.find(name); it != clips.end()) return &it->second;
            break; // a rule naming an animation the pack lacks: the model's own
        }
    return clip(c, holding);
}

const AnimationClip& CharacterModel::first_clip(std::initializer_list<std::string_view> codes, bool holding) const {
    for (auto c : codes)
        if (const auto* a = clip(c, holding)) return *a;
    return clips.at("");
}

const AnimationClip& CharacterModel::riding_clip(bool running, bool holding) const {
    if (running)
        if (const auto* clip = this->clip("L10", holding)) return *clip;
    if (const auto* clip = this->clip("P09", holding)) return *clip;
    if (classic_riding_pose) return *classic_riding_pose;
    return first_clip({"P01"}, holding);
}

void CharacterModel::sample_local(const AnimationClip& a, float time_seconds, bool loop,
                                  std::vector<BonePose>& out) const {
    out.resize(a.tracks.size());
    float t = std::isfinite(time_seconds) ? std::max(time_seconds, 0.0f) : 0.0f;
    std::size_t frame = 0;
    float frac = 0.0f;
    if (!a.frame_times_ms.empty()) {
        // The frames' own times (an EQG clip's last frame at the .ani's last key): find the frame the time falls in.
        const auto& times = a.frame_times_ms;
        const float end = static_cast<float>(times.back());
        float ms = t * AnimationClip::kMsPerSecond;
        ms = loop && end > 0.0f ? std::fmod(ms, end) : std::min(ms, end);
        auto up = std::upper_bound(times.begin(), times.end(), ms);
        if (up == times.begin()) {
            frame = 0;
        } else if (up == times.end()) {
            frame = times.size() - 1;
        } else {
            frame = static_cast<std::size_t>(up - times.begin()) - 1;
            const float span = static_cast<float>(times[frame + 1] - times[frame]);
            frac = span > 0.0f ? (ms - static_cast<float>(times[frame])) / span : 0.0f;
        }
    } else {
        float phase = t * AnimationClip::kMsPerSecond / static_cast<float>(std::max<std::uint32_t>(a.frame_ms, 1));
        float count = static_cast<float>(a.frame_count);
        phase = loop ? std::fmod(phase, count) : std::min(phase, count - 1.0f);
        frame = static_cast<std::size_t>(phase);
        frac = phase - static_cast<float>(frame);
    }
    for (std::size_t b = 0; b < a.tracks.size(); ++b) {
        const auto& keys = a.tracks[b];
        if (keys.size() == 1) {
            out[b] = keys.front();
            continue;
        }
        auto index = [&](std::size_t f) { return loop ? f % keys.size() : std::min(f, keys.size() - 1); };
        out[b] = blend(keys[index(frame)], keys[index(frame + 1)], frac);
    }
}

void CharacterModel::compose(std::span<const BonePose> local, std::vector<glm::mat4>& out) const {
    out.assign(parents.size(), glm::mat4(1.0f));
    for (auto b : order) {
        glm::mat4 m = b < local.size() ? pose_matrix(local[b]) : glm::mat4(1.0f);
        out[b] = parents[b] < 0 ? m : out[static_cast<std::size_t>(parents[b])] * m;
    }
}

void CharacterModel::sample(const AnimationClip& a, float time_seconds, bool loop, std::vector<glm::mat4>& out) const {
    std::vector<BonePose> local;
    sample_local(a, time_seconds, loop, local);
    compose(local, out);
}

void CharacterModel::skin(std::vector<glm::mat4>& bones) const {
    for (std::size_t b = 0; b < bones.size() && b < inverse_bind.size(); ++b) bones[b] = bones[b] * inverse_bind[b];
}

int CharacterModel::find_bone(std::string_view suffix) const {
    std::string exact = code + std::string(suffix);
    for (std::size_t i = 0; i < bone_names.size(); ++i)
        if (upper(bone_names[i]) == exact) return static_cast<int>(i);
    // A borrowed skeleton can keep its donor's code. Match the whole suffix
    // after three letters only: "HAIR_POINT" must not match "R_POINT".
    for (std::size_t i = 0; i < bone_names.size(); ++i) {
        std::string n = upper(bone_names[i]);
        if (n.size() == suffix.size() + 3 && n.ends_with(suffix)) return static_cast<int>(i);
    }
    return -1;
}

int CharacterModel::find_bone_prefix(std::string_view name) const {
    std::string prefix = upper(code) + std::string(name) + "_";
    for (std::size_t i = 0; i < bone_names.size(); ++i)
        if (upper(bone_names[i]).starts_with(prefix)) return static_cast<int>(i);
    std::string rest = std::string(name) + "_";
    for (std::size_t i = 0; i < bone_names.size(); ++i) {
        std::string n = upper(bone_names[i]);
        if (n.size() > 3 + rest.size() && n.compare(3, rest.size(), rest) == 0) return static_cast<int>(i);
    }
    return -1;
}

int CharacterModel::mount_point_bone(std::string_view rider_code) const {
    std::string exact = upper(std::string(rider_code)) + "_MOUNT01";
    for (std::size_t i = 0; i < bone_names.size(); ++i)
        if (upper(bone_names[i]) == exact) return static_cast<int>(i);
    for (std::size_t i = 0; i < bone_names.size(); ++i)
        if (upper(bone_names[i]) == "CHEST03_MOUNT01") return static_cast<int>(i);
    return find_bone_prefix("RIDER");
}

bool CharacterMesh::append_skin_bones(std::vector<glm::mat4>& bones, const PoseClock* clock) const {
    const auto body_count = bones.size();
    for (const auto& binding : skin_bindings)
        if (binding.host_bone >= body_count) return false;
    bones.reserve(body_count + skin_bindings.size());
    for (const auto& binding : skin_bindings) bones.push_back(bones[binding.host_bone] * binding.local);
    if (!clock) return true;
    thread_local std::vector<glm::mat4> pose;
    for (const PosedBones& p : posed) {
        const std::size_t count = p.poser ? p.poser->bone_count() : 0;
        if (count == 0 || std::size_t{p.first} + count > skin_bindings.size()) continue;
        // The hand's frame through the binding (the same for each of the item's bones), then the item's placement.
        const glm::mat4 held = bones[body_count + p.first] * p.place;
        p.poser->pose(clock->time_ms, clock->camera_view, clock->instance * held, pose);
        if (pose.size() != count) continue;
        for (std::size_t k = 0; k < count; ++k) bones[body_count + p.first + k] = held * pose[k] * p.place_inverse;
    }
    return true;
}

CharacterMesh CharacterModel::default_mesh() const {
    CharacterMesh m;
    m.emitters = clouds;
    m.vertices = vertices;
    m.indices = indices;
    m.parts = parts;
    m.materials = materials;
    m.tints.assign(materials.size(), 0);
    m.glows = glows;
    return m;
}

namespace {

// A dressed vertex's position in its influences' frames: the skinned palette (the model's bones with the inverse
// bind applied, then the mesh's skin bindings) as the renderer's skinning builds it, weighted.
template <typename Bound>
void for_each_influence(const SkinnedVertex& v, std::size_t palette_size, Bound&& bound) {
    for (std::size_t k = 0; k < v.bones.size(); ++k) {
        const float w = v.weights[static_cast<glm::length_t>(k)];
        if (k > 0 && !(w > 0.0f)) continue;
        if (v.bones[k] < palette_size) bound(static_cast<std::size_t>(v.bones[k]), w);
    }
}

} // namespace

bool bodiless_skeleton(const CharacterModel& model) {
    return !model.parents.empty() && model.indices.empty() && model.clouds.empty();
}

bool dressed_bounds(const CharacterModel& model, const CharacterMesh& mesh, glm::vec3& lo, glm::vec3& hi,
                    const AnimationClip* clip) {
    if (mesh.vertices.empty() && mesh.emitters.empty()) return false;
    std::vector<glm::mat4> frames;
    if (const AnimationClip* pose = clip ? clip : model.clip(""))
        model.sample(*pose, 0.0f, false, frames);
    else
        frames.assign(model.parents.size(), glm::mat4(1.0f));
    // Vertices hang from the skinning palette (WLD vertices are in bone space, EQG's need the inverse bind, and
    // attached EQG pieces their skin bindings); emitters from the bone's own frame, as actor_emitters places them.
    std::vector<glm::mat4> palette = frames;
    model.skin(palette);
    if (!mesh.append_skin_bones(palette)) palette.resize(frames.size());
    lo = glm::vec3(std::numeric_limits<float>::max());
    hi = glm::vec3(std::numeric_limits<float>::lowest());
    auto add = [&](const glm::vec3& at) {
        lo = glm::min(lo, at);
        hi = glm::max(hi, at);
    };
    for (const auto& v : mesh.vertices) {
        glm::mat4 skin(0.0f);
        for_each_influence(v, palette.size(), [&](std::size_t b, float w) { skin += palette[b] * w; });
        add(glm::vec3(skin * glm::vec4(v.position, 1.0f)));
    }
    for (const MeshEmitter& e : mesh.emitters) {
        const bool on_bone = e.bone >= 0 && static_cast<std::size_t>(e.bone) < frames.size();
        add(glm::vec3((on_bone ? frames[static_cast<std::size_t>(e.bone)] * e.local : e.local)[3]));
    }
    return true;
}

void add_character_tangents(const CharacterModel& model, CharacterMesh& mesh) {
    if (mesh.vertices.empty() || mesh.indices.empty() || !mesh_tangents_enabled()) return;
    std::vector<glm::mat4> palette;
    if (const AnimationClip* rest = model.clip(""))
        model.sample(*rest, 0.0f, false, palette);
    else
        palette.assign(model.parents.size(), glm::mat4(1.0f));
    model.skin(palette);
    if (!mesh.append_skin_bones(palette)) palette.resize(model.parents.size());
    const std::size_t n = mesh.vertices.size();
    std::vector<glm::mat3> skins(n);
    std::vector<glm::vec3> positions(n), normals(n);
    std::vector<glm::vec2> uvs(n);
    for (std::size_t i = 0; i < n; ++i) {
        const SkinnedVertex& v = mesh.vertices[i];
        glm::mat4 skin(0.0f);
        bool any = false;
        for_each_influence(v, palette.size(), [&](std::size_t b, float w) {
            skin += palette[b] * w;
            any = true;
        });
        if (!any) skin = glm::mat4(1.0f);
        skins[i] = glm::mat3(skin);
        positions[i] = glm::vec3(skin * glm::vec4(v.position, 1.0f));
        normals[i] = skins[i] * v.normal; // as actor.vert turns the normal
        uvs[i] = v.uv;
    }
    const auto tangents = mesh_tangents(positions, normals, uvs, mesh.indices);
    for (std::size_t i = 0; i < n; ++i) {
        glm::vec4 out(0.0f);
        const float det = glm::determinant(skins[i]);
        if (tangents[i].w != 0.0f && std::isfinite(det) && std::abs(det) > 1e-12f) {
            const glm::vec3 local = glm::inverse(skins[i]) * glm::vec3(tangents[i]);
            const float len = glm::length(local);
            // actor.vert turns the handedness again by its own skin's determinant.
            if (len > 0.0f && std::isfinite(len)) out = glm::vec4(local / len, det < 0.0f ? -tangents[i].w : tangents[i].w);
        }
        mesh.vertices[i].tangent = out;
    }
}

static std::vector<glm::vec2> bone_reach(const CharacterModel& model) {
    const std::size_t n = model.parents.size();
    // Per bone, over every key of every clip: the longest translation and the largest scale factor, never below
    // the identity's (a missing or empty track samples as it). Sampling interpolates between keys (and blends between clips)
    // with mix and a normalised slerp, which never exceed those, and a rotation keeps lengths.
    std::vector<float> longest(n, 0.0f), largest(n, 1.0f);
    const auto scan = [&](const AnimationClip& clip) {
        for (std::size_t b = 0; b < n && b < clip.tracks.size(); ++b)
            for (std::size_t k = 0; k < clip.tracks[b].size(); ++k) {
                const BonePose p = clip.tracks[b][k];
                longest[b] = std::max(longest[b], glm::length(p.translation));
                const glm::vec3 s = glm::abs(p.scale);
                largest[b] = std::max({largest[b], s.x, s.y, s.z});
            }
    };
    for (const auto& [code, clip] : model.clips) scan(clip);
    if (model.classic_riding_pose) scan(*model.classic_riding_pose);
    // Composed down the hierarchy: x bounds the bone origin's distance, y its frame's stretch.
    std::vector<glm::vec2> limits(n, glm::vec2(0.0f, 1.0f));
    for (auto b : model.order) {
        const auto parent = model.parents[b];
        const auto base = parent < 0 ? glm::vec2(0.0f, 1.0f) : limits[static_cast<std::size_t>(parent)];
        limits[b] = {base.x + base.y * longest[b], base.y * largest[b]};
    }
    return limits;
}

static float attachment_reach(const CharacterModel& model, const CharacterMesh& mesh,
                              std::span<const glm::vec2> limits, std::size_t first_vertex, std::size_t first_emitter) {
    const std::size_t n = limits.size();
    const auto reach = [&](std::size_t b, const glm::vec3& p) {
        return b < n ? limits[b].x + limits[b].y * glm::length(p) : glm::length(p);
    };
    // The skin bindings and the inverse bind (EQG) are fixed: they move a vertex into a bone's frame, so its
    // length there is exact. A binding hangs from its host bone's skinned matrix (append_skin_bones).
    const auto local = [&](std::size_t b, glm::vec3 p, std::size_t& host) {
        host = b;
        if (b >= n) {
            const auto& binding = mesh.skin_bindings[b - n];
            host = binding.host_bone;
            p = glm::vec3(binding.local * glm::vec4(p, 1.0f));
        }
        return host < model.inverse_bind.size() ? glm::vec3(model.inverse_bind[host] * glm::vec4(p, 1.0f)) : p;
    };
    const std::size_t palette = n + mesh.skin_bindings.size();
    float out = 0.0f;
    for (const auto& v : std::span(mesh.vertices).subspan(first_vertex)) {
        float r = 0.0f;
        for_each_influence(v, palette, [&](std::size_t b, float w) {
            std::size_t host = 0;
            const glm::vec3 p = local(b, v.position, host);
            r += std::abs(w) * reach(host, p);
        });
        out = std::max(out, r);
    }
    for (const MeshEmitter& e : std::span(mesh.emitters).subspan(first_emitter)) {
        const glm::vec3 p(e.local[3]);
        out = std::max(out, e.bone >= 0 ? reach(static_cast<std::size_t>(e.bone), p) : glm::length(p));
    }
    return out;
}

float dressed_reach(const CharacterModel& model, const CharacterMesh& mesh) {
    if (mesh.vertices.empty() && mesh.emitters.empty()) return 0.0f;
    return attachment_reach(model, mesh, bone_reach(model), 0, 0);
}

float CharacterLibrary::equipment_reach(const CharacterModel& model, const CharacterMesh& mesh,
                                        std::size_t first_vertex, std::size_t first_emitter) const {
    if (first_vertex == mesh.vertices.size() && first_emitter == mesh.emitters.size()) return 0.0f;
    // Only cache the immutable model this library owns. A preview or extension can supply a different one.
    auto it = cache_.find(model.code);
    if (it == cache_.end() || it->second.value.get() != &model)
        return attachment_reach(model, mesh, bone_reach(model), first_vertex, first_emitter);
    auto& limits = it->second.reach;
    if (limits.empty()) limits = bone_reach(model);
    return attachment_reach(model, mesh, limits, first_vertex, first_emitter);
}

namespace detail {

void append_wld_mesh(const wld::WldFile& w, const wld::Fragment& mf, std::size_t n, std::int64_t owner,
                     CharacterMesh& out) {
    const auto* md = mf.get<wld::MeshDef>();
    if (!md) return;
    // A 0x2C mesh with no polygons draws nothing and is left out. RoF2's global_chr IVM_DMSPRITEDEF is one: 506
    // vertices, no polygons and 17 skin pieces that each count 0, which cannot skin it.
    if (mf.type == 0x2c && md->polygons.empty()) return;
    // The pieces' counts are checked against the vertices before any is expanded: a forged count must not make a
    // vector of billions of bone indices.
    std::uint64_t covered = 0;
    for (const auto& [count, bone] : md->vertex_pieces) {
        if (bone >= n) throw std::runtime_error(mf.name + ": vertex piece names bone " + std::to_string(bone));
        covered += count;
    }
    if (!md->vertex_pieces.empty() && covered != md->positions.size())
        throw std::runtime_error(mf.name + ": vertex pieces do not cover the vertices");
    std::vector<std::uint32_t> bones;
    bones.reserve(md->positions.size());
    for (const auto& [count, bone] : md->vertex_pieces) bones.insert(bones.end(), count, bone);
    if (md->vertex_pieces.empty()) {
        if (owner < 0) throw std::runtime_error(mf.name + ": mesh has no vertex pieces and no node");
        bones.assign(md->positions.size(), static_cast<std::uint32_t>(owner));
    }
    if (bones.size() != md->positions.size())
        throw std::runtime_error(mf.name + ": vertex pieces do not cover the vertices");

    Mesh mesh = wld::build_mesh(w, *md, mf.name);
    auto vbase = static_cast<std::uint32_t>(out.vertices.size());
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        const auto& v = mesh.vertices[i];
        SkinnedVertex sv;
        sv.position = v.position;
        sv.normal = v.normal;
        sv.uv = v.uv;
        sv.bones[0] = static_cast<std::uint16_t>(bones[i]);
        out.vertices.push_back(sv);
    }
    for (const auto& part : mesh.parts) {
        const Material& mat = mesh.materials[part.material];
        // Share material entries between meshes (body and head use one palette).
        std::uint32_t mi = 0;
        for (; mi < out.materials.size(); ++mi)
            if (out.materials[mi].name == mat.name && out.materials[mi].frames == mat.frames) break;
        if (mi == out.materials.size()) {
            out.materials.push_back(mat);
            out.tints.push_back(0);
        }
        MeshPart p;
        p.first_index = static_cast<std::uint32_t>(out.indices.size());
        p.index_count = part.index_count;
        p.material = mi;
        for (std::uint32_t k = 0; k < part.index_count; ++k)
            out.indices.push_back(vbase + mesh.indices[part.first_index + k]);
        out.parts.push_back(p);
    }
}

} // namespace detail

// ---------------------------------------------------------------------------
// Archives

std::size_t CharacterArchive::archive_bytes() const { return archive ? archive->storage_bytes() : 0; }

std::size_t CharacterArchive::owned_bytes() const { return archive ? archive->owned_bytes() : 0; }

std::size_t CharacterArchive::parsed_bytes() const {
    std::size_t total = 0;
    for (const auto& w : wlds) total += w.retained_bytes();
    return total;
}

std::shared_ptr<const CharacterArchive> load_character_archive(const GameDir& game, std::string_view file,
                                                               bool halves_long_tracks) {
    auto path = game.find(file);
    if (!path) return nullptr;
    auto cache = game.shared_file_cache();
    auto out = std::make_shared<CharacterArchive>();
    out->halves_long_tracks = halves_long_tracks;
    out->archive = std::make_shared<const PfsArchive>(PfsArchive::open(*path, PfsArchive::storage_for(game, *path), cache));
    for (const auto& member : out->archive->names()) {
        if (!member.ends_with(".wld")) continue;
        auto source = out->archive;
        // Decoded again whenever its room is needed: the member is unpacked and hashed only the first time. The key
        // stands for the bytes this archive's index was made from; a changed file is another archive, with its own.
        out->wlds.push_back(wld::WldFile::deferred(stored_once(cache, [source, member] {
            auto bytes = source->read(member);
            if (!bytes) throw std::runtime_error("missing character WLD " + member);
            return std::move(*bytes);
        }), source->label() + ":" + member));
    }
    return out;
}

std::vector<std::string> luclin_character_archives(const GameDir& game) {
    // ShouldUseLuclinModel @0048e510: eqclient.ini [Defaults]
    // AllLuclinPcModelsOff, UseLuclin<Race><Male|Female> (default TRUE).
    struct Race {
        const char* ini;
        const char* male;
        const char* female;
    };
    static constexpr Race kRaces[] = {
        {"Human", "hum", "huf"},    {"Barbarian", "bam", "baf"}, {"Erudite", "erm", "erf"},
        {"WoodElf", "elm", "elf"},  {"HighElf", "him", "hif"},   {"DarkElf", "dam", "daf"},
        {"HalfElf", "ham", "haf"},  {"Dwarf", "dwm", "dwf"},     {"Troll", "trm", "trf"},
        {"Ogre", "ogm", "ogf"},     {"Halfling", "hom", "hof"},  {"Gnome", "gnm", "gnf"},
        {"Iksar", "ikm", "ikf"},    {"VahShir", "kem", "kef"},
    };
    auto flag = [&](const std::string& key, bool def) {
        return eqclient_ini_bool(game.client_defaults().get("Defaults", key), def);
    };
    std::vector<std::string> out;
    if (flag("AllLuclinPcModelsOff", false)) return out;
    for (const auto& r : kRaces)
        for (int g = 0; g < 2; ++g) {
            if (!flag(std::string("UseLuclin") + r.ini + (g ? "Female" : "Male"), true)) continue;
            std::string code = g ? r.female : r.male;
            for (const char* suffix : {"_chr2.s3d", "_chr.s3d"}) {
                std::string file = "global" + code + suffix;
                if (game.exists(file)) out.push_back(file);
            }
        }
    // The modular parts (hair, beards, helms, robes, plate) the Luclin
    // models attach.
    if (!out.empty())
        for (const char* f : {"lgequip.s3d", "lgequip2.s3d", "lgequip_amr.s3d", "lgequip_amr2.s3d", "frogequip.s3d"})
            if (game.exists(f)) out.push_back(f);
    return out;
}

bool chr_txt_entry_is_s3d(const GameDir& game, std::string_view code, std::string_view file) {
    if (lower(code).substr(0, 3) != lower(file).substr(0, 3)) return true;
    // The live client's lists name S3Ds that share the code's letters too ("kob,kob_chr" for kob_chr.s3d), where
    // RoF2's always name an EQG ("kob,kob"): such a file is taken as an S3D when one exists by that name.
    return game.exists(lower(file) + ".s3d");
}

std::vector<std::string> global_character_archives(const GameDir& game, bool luclin) {
    const auto& ini = game.client_defaults();
    const bool elementals = eqclient_ini_bool(ini.get("Defaults", "UseLuclinElementals"), true);
    std::vector<std::string> out;
    auto add = [&](std::string name) {
        name = lower(name);
        if (name.find('.') == std::string::npos) name += ".s3d";
        if (!name.ends_with(".s3d")) return;
        if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(std::move(name));
    };
    // GlobalLoad.txt: "phase,?,flags,file,text", loaded phase by phase. The
    // flags' fifth letter is C for characters and E for equipment (IT models).
    std::vector<std::string> luclin_files = luclin ? luclin_character_archives(game) : std::vector<std::string>{};
    if (auto data = game.read("Resources/GlobalLoad.txt")) {
        std::vector<std::pair<int, std::string>> entries;
        for (const auto& line : text_lines(*data)) {
            auto f = split(line, ',');
            if (f.size() < 4 || f[3].empty()) continue;
            std::string file = lower(f[3]);
            bool equipment = f[2].size() >= 5 && (f[2][4] == 'E' || f[2][4] == 'e');
            if (file.find(".eqg") != std::string::npos) continue;
            if (file.find("_chr") == std::string::npos && !equipment) continue;
            entries.emplace_back(core::msvc_atoi(f[0]), file);
        }
        std::stable_sort(entries.begin(), entries.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
        // The Luclin models load after phase 2 (ConfigureLuclinModels), so
        // their actors come before global_chr's classic ones.
        bool luclin_added = false;
        for (auto& [phase, file] : entries) {
            if (phase >= 3 && !luclin_added) {
                for (const auto& l : luclin_files) add(l);
                luclin_added = true;
            }
            add(file);
        }
        if (!luclin_added)
            for (const auto& l : luclin_files) add(l);
    } else {
        for (const auto& l : luclin_files) add(l);
        add("global_chr");
    }
    // Loaded by ConfigureLuclinModels next to the Luclin models, then the
    // extended armour textures (Global%d_amr).
    // The "Global NPC Models" load (@0x492780) skips Global5_chr2, Global5_chr and frog_mount_chr when
    // UseLuclinElementals is off, the option CreatePlayerActor's race swap obeys. Only this implicit load is gated:
    // whether an entry the player's GlobalLoad.txt names explicitly is skipped too is not confirmed, so it still
    // loads (docs/unknowns.md).
    if (elementals) add("global5_chr");
    add("global7_chr");
    for (int i = 17; i <= 23; ++i) add("global" + std::to_string(i) + "_amr");
    // GlobalLoad_chr.txt: count, then "code,file" lines (ChrTxt_Load). When
    // code and file share their first three letters the file is an EQG (see
    // chr_txt_entry_is_s3d for the live client's lists).
    if (auto data = game.read("Resources/GlobalLoad_chr.txt")) {
        auto lines = text_lines(*data);
        for (std::size_t i = 1; i < lines.size(); ++i) {
            auto f = split(lines[i], ',');
            if (f.size() < 2 || f[1].empty()) continue;
            if (!chr_txt_entry_is_s3d(game, f[0], f[1])) continue;
            add(f[1]);
        }
    }
    std::erase_if(out, [&](const std::string& n) { return !game.exists(n); });
    return out;
}

std::vector<std::string> zone_character_archives(const GameDir& game, std::string_view zone_view) {
    std::vector<std::string> out;
    std::string zone = lower(zone_view);
    if (zone.empty()) return out;
    auto add = [&](const std::string& name) {
        if (game.exists(name) && std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
    };
    add(zone + "_chr2.s3d");
    add(zone + "2_chr.s3d");
    add(zone + "_chr.s3d");
    if (auto data = game.read(zone + "_chr.txt")) {
        auto lines = text_lines(*data);
        for (std::size_t i = 1; i < lines.size(); ++i) {
            auto f = split(lines[i], ',');
            if (f.size() < 2 || f[1].empty()) continue;
            if (!chr_txt_entry_is_s3d(game, f[0], f[1])) continue; // EQG
            add(lower(f[1]) + ".s3d");
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// CharacterLibrary

namespace {

// The resource table's rule for one more definition of `key` at `level`: dropped when the name already has one at
// that level (in these tables or `base`), otherwise it becomes the one found (a later level wins). Returns whether
// it was taken.
template <typename Map>
bool add_resource(Map& map, const Map* base, const typename Map::key_type& key, int level,
                  typename Map::mapped_type value) {
    const auto bit =
        static_cast<std::uint8_t>(1u << (static_cast<unsigned>(level) & unsigned{detail::kMaxResourceLevel}));
    const auto own = map.find(key);
    std::uint8_t seen = 0;
    if (own != map.end())
        seen = own->second.levels;
    else if (base)
        if (const auto b = base->find(key); b != base->end()) seen = b->second.levels;
    if (seen & bit) return false; // nothing is kept: the next look at `base` says the same
    value.levels = static_cast<std::uint8_t>(seen | bit);
    if (own != map.end())
        own->second = value; // the key stays the first archive's, as before
    else
        map.emplace(key, value);
    return true;
}

} // namespace

constinit thread_local CharacterLookups* CharacterLookups::current_ = nullptr;

CharacterLookups::CharacterLookups() : parent_(current_) { current_ = this; }

bool CharacterLookups::active() { return current_ != nullptr; }

void CharacterLookups::note(char table, std::string_view name) {
    if (current_) current_->note_one(table, name);
}

CharacterLookups::~CharacterLookups() {
    current_ = parent_;
    if (parent_) parent_->names_.insert(names_.begin(), names_.end());
}

CharacterLookups::Names CharacterLookups::names() const {
    auto out = std::make_shared<std::vector<std::string>>(names_.begin(), names_.end());
    std::sort(out->begin(), out->end());
    return out;
}

void CharacterLookups::note(const Names& names) {
    if (current_ && names) current_->names_.insert(names->begin(), names->end());
}

void CharacterLookups::note_one(char table, std::string_view name) {
    std::string key;
    key.reserve(name.size() + 1);
    key += table;
    key += name;
    names_.insert(std::move(key));
}

void SharedCharacterCache::next_zone() {
    auto stale = [this](const auto& kv) { return kv.second.used < generation_; };
    std::erase_if(models, [&](const auto& kv) {
        if (!stale(kv)) return false;
        owners.erase(kv.second.value.get());
        return true;
    });
    std::erase_if(dresses, [&](const auto& kv) {
        // Its model gone too: its key's address may be another model's later.
        if (!stale(kv) && owners.contains(kv.first.first)) return false;
        owners.erase(kv.second.value.get());
        return true;
    });
    std::erase_if(items, stale);
    ++generation_;
}

void SharedCharacterCache::item_pack(std::uint64_t pack) {
    if (item_pack_ && *item_pack_ != pack) {
        for (const auto& kv : dresses) owners.erase(kv.second.value.get());
        dresses.clear();
        items.clear();
    }
    item_pack_ = pack;
}

bool CharacterLibrary::unaffected(const std::vector<std::string>& names) const {
    if (zone_names_.empty()) return true;
    return std::none_of(names.begin(), names.end(), [&](const std::string& n) { return zone_names_.contains(n); });
}

bool CharacterLibrary::shares(const void* p) const {
    Lock lock(*mutex_);
    check_item_pack(); // a mesh built under another pack is not handed out again, so its GPU copy is not kept
    if (!shared_ || !p) return false;
    auto it = shared_->owners.find(p);
    if (it == shared_->owners.end() || !unaffected(it->second.lookups)) return false;
    return !it->second.model || shares(it->second.model);
}

namespace detail {

void CharacterTables::add(const CharacterArchive& ca, std::size_t ai, int level, const CharacterTables* base,
                          std::unordered_set<std::string>* names) {
    // A zone archive's names, whether or not they win over a global one's (conservative: an entry that looked one
    // up is not shared here).
    auto zone_name = [&](char table, std::string_view name) {
        if (!names) return;
        std::string key;
        key.reserve(name.size() + 1);
        key += table;
        key.append(name);
        names->insert(std::move(key));
    };
    // A bone's clip list, from base's when these tables have none yet.
    auto clip_list = [&](std::string_view bone) -> std::vector<ClipCode>& {
        auto [it, fresh] = clips_by_bone.try_emplace(std::string(bone));
        if (fresh && base)
            if (auto b = base->clips_by_bone.find(std::string(bone)); b != base->clips_by_bone.end())
                it->second = b->second;
        return it->second;
    };
    for (const auto& name : ca.archive->names())
        if (!name.ends_with(".wld")) {
            files.try_emplace(lower(name), ai);
            zone_name('f', lower(name));
        }
    std::string label = lower(ca.archive->label());
    // The equipment archives hold Luclin materials too: the eye colours CHR_EYE<nnn>_MDF (lgequip, and
    // the Froglok's in frogequip) that ActorClient::sub_0040c350 puts on the eyes.
    const bool equip = label.starts_with("lgequip") || label.starts_with("frogequip");
    bool luclin_wld = is_luclin_archive(label) || label.find("_amr") != std::string::npos || equip;
    for (const auto& w : ca.wlds) {
        w.visit_character_index([&](wld::Ref ref, std::uint32_t type, std::string_view name, const wld::TrackRef* t) {
            if (name.empty()) return;
            if (type == 0x30) {
                (luclin_wld ? luclin_materials : other_materials).try_emplace(upper(name), FragmentLoc{&w, ref});
                zone_name('l', upper(name));
            }
            if (type == 0x14) {
                constexpr std::string_view kSuffix = "_ACTORDEF";
                std::string actor_name = upper(name);
                if (!actor_name.ends_with(kSuffix)) return;
                std::string code = actor_name.substr(0, actor_name.size() - kSuffix.size());
                zone_name(equip ? 'p' : 'a', code);
                // Luclin modular parts (hair, beards, helms, robes, plate)
                // are IT<n> actors of the lgequip archives; their numbers
                // overlap ordinary items, so they are kept apart.
                if (equip)
                    add_resource(luclin_parts, base ? &base->luclin_parts : nullptr, code, level,
                                 FragmentLoc{&w, ref});
                else {
                    add_resource(actors, base ? &base->actors : nullptr, code, level, FragmentLoc{&w, ref});
                    actor_wlds.try_emplace(std::pair{&w, code}, FragmentLoc{&w, ref});
                }
            } else if (type == 0x36) {
                add_resource(meshes, base ? &base->meshes : nullptr, upper(name), level, FragmentLoc{&w, ref});
                zone_name('m', upper(name));
            } else if (t) {
                zone_name('t', name);
                if (is_clip_code(name) && name.size() > 3) zone_name('c', name.substr(3));
                if (is_clip_code(name) && name.size() > 4) zone_name('c', name.substr(4));
                if (!add_resource(tracks, base ? &base->tracks : nullptr, name, level,
                                  TrackLoc{&w, *t, ca.halves_long_tracks}))
                    return;
                if (is_clip_code(name) && name.size() > 3) {
                    auto& clips = clip_list(name.substr(3));
                    ClipCode code(name.substr(0, 3));
                    if (std::find(clips.begin(), clips.end(), code) == clips.end()) clips.push_back(code);
                    // Luclin models name their takes with a fourth letter
                    // (C01A, L10B): index that reading too.
                    if (name.size() > 4 && (name[3] == 'A' || name[3] == 'B')) {
                        auto& luclin = clip_list(name.substr(4));
                        ClipCode code4(name.substr(0, 4));
                        if (std::find(luclin.begin(), luclin.end(), code4) == luclin.end())
                            luclin.push_back(code4);
                    }
                }
            }
        });
    }
}

} // namespace detail

CharacterArchiveIndex::CharacterArchiveIndex(std::vector<std::shared_ptr<const CharacterArchive>> archives,
                                             std::vector<int> levels)
    : archives_(std::move(archives)) {
    for (std::size_t ai = 0; ai < archives_.size(); ++ai)
        tables_.add(*archives_[ai], ai, ai < levels.size() ? levels[ai] : kZoneResourceLevel, nullptr, nullptr);
}

void CharacterArchiveIndex::swap(CharacterArchiveIndex& other) noexcept {
    // Both sets of archives stay owned until their borrowed table keys have changed owners too.
    using std::swap;
    swap(archives_, other.archives_);
    swap(tables_, other.tables_);
}

void CharacterLibrary::swap(CharacterLibrary& other) noexcept {
    using std::swap;
    swap(archives_, other.archives_);
    swap(globals_, other.globals_);
    swap(tables_, other.tables_);
    swap(zone_names_, other.zone_names_);
    swap(mutex_, other.mutex_);
    swap(cache_, other.cache_);
    swap(dress_cache_, other.dress_cache_);
    swap(dress_sweep_at_, other.dress_sweep_at_);
    swap(item_cache_, other.item_cache_);
    swap(shared_, other.shared_);
    swap(eqg_, other.eqg_);
    swap(own_, other.own_);
    swap(appearance_, other.appearance_);
}

CharacterLibrary::CharacterLibrary(std::vector<std::shared_ptr<const CharacterArchive>> archives,
                                   std::vector<int> levels, std::size_t first_zone_archive)
    : archives_(std::move(archives)) {
    for (std::size_t ai = 0; ai < archives_.size(); ++ai)
        tables_.add(*archives_[ai], ai, ai < levels.size() ? levels[ai] : kZoneResourceLevel, nullptr,
                    ai >= first_zone_archive ? &zone_names_ : nullptr);
}

CharacterLibrary::CharacterLibrary(std::shared_ptr<const CharacterArchiveIndex> globals,
                                   std::vector<std::shared_ptr<const CharacterArchive>> zone_archives)
    : globals_(std::move(globals)) {
    const auto* base = globals_ ? &globals_->tables_ : nullptr;
    if (globals_) archives_ = globals_->archives_;
    const std::size_t first = archives_.size();
    archives_.insert(archives_.end(), zone_archives.begin(), zone_archives.end());
    for (std::size_t ai = first; ai < archives_.size(); ++ai)
        tables_.add(*archives_[ai], ai, kZoneResourceLevel, base, &zone_names_);
}

namespace {

using SteadyClock = std::chrono::steady_clock;
std::int64_t clock_ns(SteadyClock::time_point t) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
}
long long ms_since(std::int64_t began_ns, std::int64_t end_ns) {
    return end_ns > began_ns ? std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::nanoseconds(end_ns - began_ns)).count()
                             : 0;
}
void atomic_max(std::atomic<std::int64_t>& target, std::int64_t value) {
    std::int64_t seen = target.load(std::memory_order_relaxed);
    while (value > seen && !target.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {}
}

// One list of archives opened together with the others in a single parallel batch. `archives` and `errors` are
// indexed like `names`, so results go back in list order.
struct ArchiveOpenList {
    const std::vector<std::string>* names = nullptr;
    const std::unordered_set<std::string>* halving = nullptr;
    std::vector<std::shared_ptr<const CharacterArchive>> archives;
    std::vector<std::string> errors;
    std::atomic<std::int64_t>* last_end_ns = nullptr;
    std::vector<std::shared_ptr<const CharacterArchive>> result;
};

// Opens every name of every list in one parallel_for, grain one or a few archives so the pool also serves zone
// ahead. The tables are still built afterwards in list order, so load order and overrides are unchanged.
void open_archive_lists(const GameDir& game, std::vector<ArchiveOpenList>& lists) {
    struct Item {
        ArchiveOpenList* list;
        std::size_t index;
    };
    std::vector<Item> items;
    std::size_t total = 0;
    for (auto& l : lists) total += l.names->size();
    items.reserve(total);
    for (auto& l : lists) {
        l.archives.resize(l.names->size());
        l.errors.resize(l.names->size());
        for (std::size_t i = 0; i < l.names->size(); ++i) items.push_back({&l, i});
    }
    const std::size_t workers = core::workers() ? static_cast<std::size_t>(core::workers()->workers()) + 1 : 1;
    const std::size_t grain = items.size() > workers * 4 ? 2 : 1;
    core::parallel_for_nested(items.size(), grain, [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            Item& item = items[i];
            ArchiveOpenList& list = *item.list;
            const std::string& name = (*list.names)[item.index];
            try {
                list.archives[item.index] =
                    load_character_archive(game, name, list.halving && list.halving->contains(name));
            } catch (const std::exception& e) {
                list.errors[item.index] = e.what();
            }
            if (list.last_end_ns) atomic_max(*list.last_end_ns, clock_ns(SteadyClock::now()));
        }
    });
    for (auto& l : lists) {
        l.result.reserve(l.archives.size());
        for (std::size_t i = 0; i < l.archives.size(); ++i) {
            if (!l.errors[i].empty()) log::warn("character archive {}: {}", (*l.names)[i], l.errors[i]);
            else if (l.archives[i]) l.result.push_back(std::move(l.archives[i]));
        }
    }
}

} // namespace

std::vector<std::shared_ptr<const CharacterArchive>> CharacterLibrary::open_archives(
    const GameDir& game, const std::vector<std::string>& names, const std::unordered_set<std::string>& halving) {
    std::vector<ArchiveOpenList> lists(1);
    lists[0].names = &names;
    lists[0].halving = &halving;
    open_archive_lists(game, lists);
    return std::move(lists[0].result);
}

std::unordered_map<std::string, int> global_archive_levels(const GameDir& game) {
    std::unordered_map<std::string, int> out;
    if (auto data = game.read("Resources/GlobalLoad.txt"))
        for (const auto& line : text_lines(*data)) {
            auto f = split(line, ',');
            if (f.size() < 4 || f[3].empty()) continue;
            std::string file = lower(f[3]);
            if (file.find('.') == std::string::npos) file += ".s3d";
            bool t = !f[2].empty() && (f[2][0] == 'T' || f[2][0] == 't');
            out.try_emplace(file, t ? kGlobalResourceLevel : kZoneResourceLevel);
        }
    return out;
}

std::unordered_set<std::string> long_track_archives(const GameDir& game, bool luclin) {
    std::unordered_set<std::string> out;
    if (auto data = game.read("Resources/GlobalLoad.txt"))
        for (const auto& line : text_lines(*data)) {
            auto f = split(line, ',');
            if (f.size() < 4 || f[3].empty() || f[2].size() < 4 || (f[2][3] != 'T' && f[2][3] != 't')) continue;
            std::string file = lower(f[3]);
            if (file.find('.') == std::string::npos) file += ".s3d";
            out.insert(std::move(file));
        }
    // ConfigureLuclinModels' global<code>_chr2 / _chr, not the equipment archives listed after them.
    if (luclin)
        for (auto& file : luclin_character_archives(game))
            if (file.starts_with("global")) out.insert(std::move(file));
    return out;
}

namespace {

// Each opened global archive's level (global_archive_levels; 0 when unlisted).
std::vector<int> levels_of(const std::vector<std::shared_ptr<const CharacterArchive>>& list,
                           const std::unordered_map<std::string, int>& by_name) {
    std::vector<int> out;
    out.reserve(list.size());
    for (const auto& a : list) {
        std::string label = lower(a->archive->label());
        if (auto slash = label.find_last_of("/\\"); slash != std::string::npos) label = label.substr(slash + 1);
        auto it = by_name.find(label);
        out.push_back(it == by_name.end() ? kGlobalResourceLevel : it->second);
    }
    return out;
}

} // namespace

std::uint32_t CharacterLibrary::new_armor_filter() const {
    return appearance_ ? appearance_->new_armor_filter() : 0u;
}

void CharacterLibrary::set_new_armor_filter(std::uint32_t filter) const {
    if (appearance_) appearance_->set_new_armor_filter(filter);
}

std::shared_ptr<const game::AppearanceData> load_appearance_data(const GameDir& game) {
    auto data = std::make_shared<game::AppearanceData>();
    auto text = [&](std::string_view file) -> std::string {
        auto bytes = game.read(file);
        return bytes ? std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size()) : std::string();
    };
    data->npc_tints = game::ColorTable::parse(text("Resources/npct.ini"));
    data->item_tints = game::ColorTable::parse(text("Resources/itmt.ini"));
    data->new_armor.parse_tags(text("Resources/NewArmorTagData.txt"));
    data->new_armor.parse_adjustments(text("Resources/NewArmorAdjData.txt"));
    data->customization.parse(text("Resources/PlayerCustomization.txt"));
    data->actor_tags.parse(text("Resources/ActorTagInfo.txt"));
    data->held_item_switches.parse(text("Resources/moddat.ini"));
    // [Defaults] ActorNewArmorFilter (0xe63518), default 24.
    if (auto filter = game.client_defaults().get("Defaults", "ActorNewArmorFilter"))
        data->set_new_armor_filter(static_cast<std::uint32_t>(std::strtoul(filter->c_str(), nullptr, 10)));
    log::info("appearance data: {} NPC tints, {} item tints, {} hero's forge tags, {} adjustments, {} customization entries, "
              "{} actor tags ({} shields), {} models with held-model switches",
              data->npc_tints.values.size(), data->item_tints.values.size(), data->new_armor.tag_count(),
              data->new_armor.adjustment_count(), data->customization.size(), data->actor_tags.record_count(),
              data->actor_tags.shield_count(), data->held_item_switches.size());
    return data;
}

CharacterLibrary CharacterLibrary::load(const GameDir& game, std::string_view zone, bool luclin) {
    const core::profile::Zone timed("character archives");
    auto list = open_archives(game, global_character_archives(game, luclin), long_track_archives(game, luclin));
    auto zone_list = open_archives(game, zone_character_archives(game, zone));
    std::vector<int> levels = levels_of(list, global_archive_levels(game));
    auto globals = std::make_shared<const CharacterArchiveIndex>(std::move(list), std::move(levels));
    CharacterLibrary lib(globals, std::move(zone_list));
    lib.set_eqg_store(std::make_shared<EqgCharacterStore>(game, uses_native_world(game, zone)));
    lib.set_appearance_data(load_appearance_data(game));
    lib.shared_items_ = std::make_shared<SharedCharacterCache>();
    lib.set_model_archive_store(std::make_shared<ModelArchiveStore>(
        game, ModelArchiveStore::Sources{globals, lib.eqg_, lib.appearance_, lib.mutex_, lib.shared_items_}));
    return lib;
}

std::shared_ptr<const CharacterLibrary> CharacterArchiveCache::library_for_zone(const GameDir& game,
                                                                               std::string_view zone) {
    auto prepared = std::exchange(prepared_, nullptr);
    if (prepared && prepared_zone_ == lower(zone)) return prepared;
    prepared.reset();
    return make_library(game, zone);
}

std::shared_ptr<const CharacterLibrary> CharacterArchiveCache::prepare(const GameDir& game, std::string_view zone) {
    drop_prepared();
    prepared_ = make_library(game, zone);
    prepared_zone_ = lower(zone);
    return prepared_;
}

void CharacterArchiveCache::drop_prepared() {
    prepared_.reset();
}

std::shared_ptr<const CharacterLibrary> CharacterArchiveCache::make_library(const GameDir& game,
                                                                            std::string_view zone) {
    const core::profile::Zone timed("character archives");
    auto memory = [](std::string_view group, const auto& archives) {
        if (auto rss = platform::resident_memory())
            log::debug("memory checkpoint: character archives {}: resident {:.2f} MiB", group, double(*rss) / (1024.0 * 1024.0));
        if (auto commit = platform::private_commit_memory())
            log::debug("memory checkpoint: character archives {}: private commit {:.2f} MiB", group,
                       double(*commit) / (1024.0 * 1024.0));
        std::size_t mapped = 0, owned = 0, parsed = 0;
        constexpr double mib = 1024.0 * 1024.0;
        for (const auto& a : archives) {
            const auto heap = a->owned_bytes();
            const auto file = a->archive_bytes() - heap;
            const auto wld = a->parsed_bytes();
            mapped += file;
            owned += heap;
            parsed += wld;
            log::debug("memory archive: {} {}: mapped {:.2f} MiB, heap {:.2f} MiB, parsed WLD estimate {:.2f} MiB",
                       group, a->archive->label(), double(file) / mib, double(heap) / mib, double(wld) / mib);
        }
        log::info("memory archives: {}: {} archives, mapped {:.2f} MiB, heap {:.2f} MiB, parsed WLD estimate {:.2f} MiB",
                  group, archives.size(), double(mapped) / mib, double(owned) / mib, double(parsed) / mib);
    };
    const auto t0 = SteadyClock::now();
    const std::int64_t open_began_ns = clock_ns(t0);
    const bool had_globals = loaded_;
    std::vector<std::string> global_names, zone_names;
    std::unordered_set<std::string> global_halving;
    std::atomic<std::int64_t> global_end_ns{0}, zone_end_ns{0};
    std::vector<ArchiveOpenList> lists;
    auto add_list = [&](const std::vector<std::string>& names, const std::unordered_set<std::string>& halving,
                        std::atomic<std::int64_t>& end) {
        ArchiveOpenList l;
        l.names = &names;
        l.halving = &halving;
        l.last_end_ns = &end;
        lists.push_back(std::move(l));
    };
    if (!had_globals) {
        global_names = global_character_archives(game, luclin_);
        global_halving = long_track_archives(game, luclin_);
        add_list(global_names, global_halving, global_end_ns);
    }
    zone_names = zone_character_archives(game, zone);
    const std::unordered_set<std::string> no_halving;
    add_list(zone_names, no_halving, zone_end_ns);
    open_archive_lists(game, lists);
    // The global and zone lists ran in one batch; the indexes and libraries are still built in load order below.
    auto zone_list = std::move(lists.back().result);
    if (!had_globals) {
        auto list = std::move(lists.front().result);
        log::info("character archives: open {} global archives: {} ms", list.size(),
                  ms_since(open_began_ns, global_end_ns.load()));
        memory("global", list);
        const auto t_index = SteadyClock::now();
        auto levels = levels_of(list, global_archive_levels(game));
        globals_ = std::make_shared<const CharacterArchiveIndex>(std::move(list), std::move(levels));
        log::info("character archives: index global archives: {} ms",
                  std::chrono::duration_cast<std::chrono::milliseconds>(SteadyClock::now() - t_index).count());
        eqg_ = std::make_shared<EqgCharacterStore>(game);
        const auto t_appearance = SteadyClock::now();
        appearance_ = load_appearance_data(game);
        log::info("character archives: appearance data: {} ms",
                  std::chrono::duration_cast<std::chrono::milliseconds>(SteadyClock::now() - t_appearance).count());
        shared_ = std::make_shared<SharedCharacterCache>();
        mutex_ = std::make_shared<std::recursive_mutex>();
        own_ = std::make_shared<ModelArchiveStore>(
            game, ModelArchiveStore::Sources{globals_, eqg_, appearance_, mutex_, shared_});
        loaded_ = true;
        log::info("character archives: {} global{} in {} ms", globals_->archives().size(), luclin_ ? " (with Luclin models)" : "",
                  std::chrono::duration_cast<std::chrono::milliseconds>(SteadyClock::now() - t0).count());
    }
    // Only the zone's own archives are read and indexed here; the global ones' index is shared.
    log::info("character archives: open {} zone archives ({}): {} ms", zone_list.size(), zone,
              ms_since(open_began_ns, zone_end_ns.load()));
    memory(zone, zone_list);
    const auto t_zone = SteadyClock::now();
    auto lib = std::make_shared<CharacterLibrary>(globals_, std::move(zone_list));
    {
        // the last zone's library may still be in use on another thread
        const core::profile::LockGuard lock(*mutex_, "wait for the character library");
        own_->next_zone();
        shared_->next_zone();
        eqg_->next_zone(); // after the shared cache has released its cold model references
    }
    lib->set_mutex(mutex_);
    // A code can identify a different creature on either side of a zone line.
    // Keep native models and their atlases out of the shared stock caches.
    if (uses_native_world(game, zone)) {
        lib->set_eqg_store(std::make_shared<EqgCharacterStore>(game, true));
    } else {
        lib->set_shared_cache(shared_);
        lib->set_eqg_store(eqg_);
    }
    lib->set_model_archive_store(own_);
    lib->set_appearance_data(appearance_);
    log::info("character archives: zone index ({}): {} ms", zone,
              std::chrono::duration_cast<std::chrono::milliseconds>(SteadyClock::now() - t_zone).count());
    return lib;
}

void ModelArchiveStore::next_zone() {
    // Per-code libraries outlive a zone. Release their local references just as a zone library would,
    // leaving in-flight users' shared_ptrs and the global pool's generation tracking intact.
    for (const auto& kv : libraries_)
        if (kv.second) kv.second->clear_local_looks();
}

std::shared_ptr<const CharacterLibrary> ModelArchiveStore::library(std::string_view code_view) {
    std::string code = upper(code_view);
    if (auto it = libraries_.find(code); it != libraries_.end()) return it->second;
    std::shared_ptr<const CharacterLibrary> result;
    std::string file = lower(code) + "_chr.s3d";
    if (game_.exists(file)) {
        auto archives = CharacterLibrary::open_archives(game_, {file});
        if (!archives.empty()) {
            auto lib = std::make_shared<CharacterLibrary>(sources_.globals, std::move(archives));
            if (lib->has_model(code)) {
                if (sources_.mutex) lib->set_mutex(sources_.mutex);
                lib->set_eqg_store(sources_.eqg);
                lib->set_appearance_data(sources_.appearance);
                lib->shared_items_ = sources_.shared_items;
                log::info("character model {}: from {} (no global or zone archive has it)", code, file);
                result = std::move(lib);
            }
        }
    }
    libraries_.emplace(std::move(code), result);
    return result;
}

std::shared_ptr<const CharacterLibrary> ModelArchiveStore::opened(std::string_view code) const {
    auto it = libraries_.find(upper(code));
    return it == libraries_.end() ? nullptr : it->second;
}

std::optional<std::vector<std::byte>> ModelArchiveStore::read_file(std::string_view name) const {
    for (const auto& [code, lib] : libraries_)
        if (lib && lib->has_file(name)) return lib->read_file(name);
    return std::nullopt;
}

bool ModelArchiveStore::has_file(std::string_view name) const {
    return std::any_of(libraries_.begin(), libraries_.end(), [&](const auto& l) { return l.second && l.second->has_file(name); });
}

bool CharacterLibrary::has_model(std::string_view code) const {
    Lock lock(*mutex_);
    if (actors().contains(upper(code)) || (eqg_ && eqg_->has_model(code))) return true;
    return own_ && own_->library(code) != nullptr;
}

std::vector<std::string> CharacterLibrary::model_codes() const {
    Lock lock(*mutex_);
    wld::WldFile::ReadScope wld_reads;
    std::vector<std::string> out;
    auto consider = [&](const std::string& code, const FragmentLoc& loc) {
        // Skeletal actors only; IT<n> are item models.
        if (code.size() > 2 && code.starts_with("IT") && std::isdigit(static_cast<unsigned char>(code[2]))) return;
        const auto& actor = loc.fragment()->as<wld::ActorDef>();
        // NOLINTBEGIN(clang-analyzer-core.NullDereference): false positive, the actor tables hold only non-null locations.
        bool skeletal = std::any_of(actor.sprites.begin(), actor.sprites.end(),
                                    [&](wld::Ref r) { return loc.first->get<wld::SkeletonRef>(r) != nullptr; });
        // NOLINTEND(clang-analyzer-core.NullDereference)
        if (skeletal) out.push_back(code);
    };
    for (const auto& [code, loc] : tables_.actors) consider(code, loc);
    if (globals_)
        for (const auto& [code, loc] : globals_->tables_.actors)
            if (!tables_.actors.contains(code)) consider(code, loc); // else the zone's definition won

    std::sort(out.begin(), out.end());
    return out;
}

const CharacterLibrary::TrackLoc* CharacterLibrary::track(const std::string& name) const {
    return tracks().find(name);
}

std::optional<std::vector<std::byte>> CharacterLibrary::read_file(std::string_view name,
                                                                std::string_view item_archive) const {
    const core::profile::Zone timed("character file");
    // An extension item model's texture (.blp): where it came from, for the log (--verbose).
    const bool item_texture = lower(name).ends_with(".blp");
    // The name tables and the archives never change once the library is made, so a file of theirs is unpacked without
    // the mutex: a crowd's textures do not wait for the models built meanwhile.
    if (const std::size_t* index = files().find(lower(name))) {
        if (item_texture) log::debug("character file {}: from the game's archives", name);
        return archives_[*index]->archive->read(name);
    }
    if (eqg_) {
        // Which archive has it is looked up with the mutex; unpacking needs only the archive.
        std::shared_ptr<const PfsArchive> archive;
        {
            Lock lock(*mutex_);
            if (const auto it = eqg_->atlases_.find(lower(name)); it != eqg_->atlases_.end()) return it->second;
            archive = eqg_->file_archive(name, item_archive);
        }
        if (archive) {
            if (item_texture) log::debug("character file {}: from the EQG models", name);
            return archive->read(name);
        }
    }
    Lock lock(*mutex_);
    if (own_)
        if (auto data = own_->read_file(name)) {
            if (item_texture) log::debug("character file {}: from Hailstone's own models", name);
            return data;
        }
    // The textures of an extension's item models (assets/item_model_hooks.h), then of its spawn models
    // (assets/actor_model_hooks.h).
    if (auto data = read_extra_item_file(name)) return data;
    return read_extra_actor_file(name);
}

bool CharacterLibrary::has_file(std::string_view name) const {
    Lock lock(*mutex_);
    return files().contains(lower(name)) || (eqg_ && eqg_->has_file(name)) || (own_ && own_->has_file(name));
}

std::shared_ptr<const CharacterModel> CharacterLibrary::model(std::string_view code_view) const {
    Lock lock(*mutex_);
    wld::WldFile::ReadScope wld_reads;
    std::string code = upper(code_view);
    if (auto it = cache_.find(code); it != cache_.end()) {
        if (it->second.ahead == Ahead::Unworn) {
            it->second.ahead = Ahead::Worn;
            if (shared_)
                if (auto kept = shared_->models.find(code);
                    kept != shared_->models.end() && kept->second.value == it->second.value)
                    kept->second.used = shared_->generation();
        }
        CharacterLookups::note(it->second.lookups);
        return it->second.value;
    }
    if (shared_)
        if (auto it = shared_->models.find(code); it != shared_->models.end() && unaffected(it->second.lookups)) {
            it->second.used = shared_->generation();
            CharacterLookups::note(it->second.lookups);
            cache_.emplace(code, CachedModel{it->second.value, it->second.lookups});
            return it->second.value;
        }
    std::optional<CharacterLookups> rec;
    if (shared_ || CharacterLookups::active()) rec.emplace();
    std::shared_ptr<const CharacterModel> m;
    if (eqg_ && eqg_->native_world_ && code.find_first_of("/\\:") == std::string::npos && eqg_->game_.exists(lower(code) + ".glb"))
        m = eqg_->model(code);
    if (!m && actors().contains(code)) {
        try {
            // Not made const, so /debug_anipack reload may lay the packs' files into it again in place
            // (assets::merge_pack_reload); it is handed out as const.
            auto built = std::make_shared<CharacterModel>(build(code));
            note_pack_model(built, mutex_);
            m = std::move(built);
        } catch (const std::exception& e) {
            log::warn("character model {}: {}", code, e.what());
        }
    }
    if (!m && eqg_) m = eqg_->model(code);
    if (!m && own_)
        if (auto lib = own_->library(code)) m = lib->model(code);
    CharacterLookups::Names names = rec ? rec->names() : nullptr;
    if (shared_ && names && unaffected(*names) && !shared_->models.contains(code)) {
        shared_->models.emplace(code, SharedCharacterCache::Entry<std::shared_ptr<const CharacterModel>>{
                                          m, names, shared_->generation()});
        if (m) shared_->owners[m.get()] = {names, nullptr};
    }
    cache_.emplace(code, CachedModel{m, std::move(names)});
    return m;
}

void CharacterLibrary::build_ahead(std::string_view code_view) const {
    Lock lock(*mutex_);
    const std::string code = upper(code_view);
    if (cache_.contains(code)) return;
    // In the shared cache it stays as the last zone left it (0: made here) until a spawn asks.
    std::uint64_t used = 0;
    if (shared_)
        if (auto it = shared_->models.find(code); it != shared_->models.end()) used = it->second.used;
    const auto built = model(code);
    if (shared_)
        if (auto it = shared_->models.find(code); it != shared_->models.end() && it->second.value == built)
            it->second.used = used;
    cache_.at(code).ahead = Ahead::Unworn;
}

CharacterLibrary::AheadUse CharacterLibrary::finish_ahead() const {
    Lock lock(*mutex_);
    AheadUse out;
    std::erase_if(cache_, [&](const auto& kv) {
        const CachedModel& cached = kv.second;
        if (cached.ahead == Ahead::Worn) ++out.worn;
        if (cached.ahead != Ahead::Unworn) return false;
        ++out.unworn;
        if (shared_)
            if (auto it = shared_->models.find(kv.first);
                it != shared_->models.end() && it->second.used == 0 && it->second.value == cached.value) {
                shared_->owners.erase(cached.value.get());
                shared_->models.erase(it);
            }
        return true;
    });
    return out;
}

std::vector<std::string> CharacterLibrary::worn_models() const {
    Lock lock(*mutex_);
    std::vector<std::string> out;
    for (const auto& [code, cached] : cache_)
        if (cached.value && cached.ahead != Ahead::Unworn) out.push_back(code);
    std::ranges::sort(out);
    return out;
}

CharacterModel CharacterLibrary::build(std::string_view code_view) const {
    const core::profile::Zone timed("character model");
    Lock lock(*mutex_);
    wld::WldFile::ReadScope wld_reads;
    std::string code = upper(code_view);
    const FragmentLoc* actor = actors().find(code);
    if (!actor) throw std::runtime_error("no actor " + code + "_ACTORDEF");
    auto model = build_actor(code, *actor->first, *actor->fragment());
    // The player's animation packs (display.animation_packs) lay their clips over the model's own and borrowed ones.
    apply_animation_packs(model);
    model.compact_animations();
    return model;
}

namespace {

// The skeleton of an actor's sprite list, or nullptr for a static actor.
const wld::Skeleton* actor_skeleton(const wld::WldFile& w, const wld::ActorDef& actor) {
    for (wld::Ref s : actor.sprites)
        if (const auto* sr = w.get<wld::SkeletonRef>(s))
            if (const auto* sk = w.get<wld::Skeleton>(sr->skeleton)) return sk;
    return nullptr;
}

} // namespace

CharacterModel CharacterLibrary::build_actor(const std::string& code, const wld::WldFile& w,
                                             const wld::Fragment& actor_fragment) const {
    const auto& actor = actor_fragment.as<wld::ActorDef>();

    const wld::Skeleton* sk = actor_skeleton(w, actor);
    if (!sk) return build_static_actor(code, w, actor);
    const std::size_t n = sk->nodes.size();
    if (n == 0 || n > 1024) throw std::runtime_error("bad skeleton node count");

    CharacterModel m;
    m.code = code;
    m.source = w.label();
    m.luclin = is_luclin_archive(lower(w.label().substr(0, w.label().find(':'))));
    m.bounding_radius = sk->bounding_radius;

    // Hierarchy from the child lists; each node has at most one parent.
    m.parents.assign(n, -1);
    for (std::size_t i = 0; i < n; ++i)
        for (auto c : sk->nodes[i].children) {
            if (c < 0 || static_cast<std::size_t>(c) >= n || static_cast<std::size_t>(c) == i ||
                m.parents[static_cast<std::size_t>(c)] != -1)
                throw std::runtime_error("bad skeleton hierarchy");
            m.parents[static_cast<std::size_t>(c)] = static_cast<std::int32_t>(i);
        }
    for (std::size_t i = 0; i < n; ++i)
        if (m.parents[i] < 0) m.order.push_back(static_cast<std::uint32_t>(i));
    for (std::size_t k = 0; k < m.order.size(); ++k)
        for (auto c : sk->nodes[m.order[k]].children) m.order.push_back(static_cast<std::uint32_t>(c));
    if (m.order.size() != n) throw std::runtime_error("cycle in skeleton");

    // Rest pose: each node's own track (frame 0).
    AnimationClip rest;
    rest.tracks.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (sk->nodes[i].name == code + "_BLD_DAG") m.blood_bone = static_cast<int>(i);
        const auto* f = w.resolve(sk->nodes[i].track);
        m.bone_names.push_back(f ? f->name : std::string());
        const auto* ref = f ? f->get<wld::TrackRef>() : nullptr;
        const auto* def = ref ? w.get<wld::TrackDef>(ref->track) : nullptr;
        // RoF2 uses identity for the torch's root (EQGraphicsDX9 @0x1003ee70). Its stored scale
        // would shrink both the torch and its clouds. An unnamed track takes the node's name.
        const auto& name = f && !f->name.empty() ? f->name : sk->nodes[i].name;
        const bool use_key = def && !def->frames.empty() && name != "IT36_TRACK";
        rest.tracks[i].push_back(use_key ? to_pose(def->frames.front()) : BonePose{});
    }
    std::unordered_map<const wld::Fragment*, std::shared_ptr<const EmitterDefinition>> clouds;
    for (std::size_t i = 0; i < n; ++i) {
        const auto* f = w.resolve(sk->nodes[i].sprite);
        if (!f || !f->holds<wld::ParticleCloud>()) continue;
        // Duplicate named clouds use the first definition, just as the zone's WLD cloud registry does.
        if (const auto* first = w.find(f->name); first && first->holds<wld::ParticleCloud>()) f = first;
        auto& definition = clouds[f];
        if (!definition) {
            Lock lock(*mutex_);
            // The WLD by its object (which stays put while its archive is open) and its label: two WLDs open at once
            // are told apart even unlabelled, and one made later at a freed one's address under its label is the same file.
            auto& known = cloud_definitions_[std::to_string(reinterpret_cast<std::uintptr_t>(&w)) + '\n' + w.label() +
                                             '\n' + f->name];
            definition = known.lock();
            if (!definition) {
                const auto& cloud = f->as<wld::ParticleCloud>();
                auto texture = particle_texture(w, cloud.sprite);
                if (!texture) continue;
                definition = std::make_shared<const EmitterDefinition>(particle_cloud_definition(cloud, *texture, f->name));
                known = definition;
            }
        }
        m.clouds.push_back({static_cast<int>(i), glm::mat4(1.0f), {}, code, definition});
    }
    const auto* race_model = game::find_model_code(code);
    const std::array<std::string, 3> name_dags{code + "HEAD_POINT_DAG", code + "HE_DAG",
        race_model && race_model->gender == 1 ? "HUFHEAD_POINT_DAG" : "HUMHEAD_POINT_DAG"};
    for (const auto& name : name_dags) {
        for (std::size_t i = 0; i < n; ++i)
            if (sk->nodes[i].name == name) { m.name_bone = static_cast<int>(i); break; }
        if (m.name_bone >= 0) break;
    }

    // Meshes: the skeleton's list (flag 0x200) or the nodes' sprites.
    std::vector<std::pair<wld::Ref, std::int64_t>> sprites; // sprite, owning node or -1
    for (wld::Ref r : sk->meshes) sprites.emplace_back(r, -1);
    if (sprites.empty())
        for (std::size_t i = 0; i < n; ++i)
            if (sk->nodes[i].sprite) sprites.emplace_back(sk->nodes[i].sprite, static_cast<std::int64_t>(i));
    std::unordered_set<const wld::Fragment*> seen;
    CharacterMesh geometry;
    bool only_old_meshes = true; // every body mesh a 0x2C
    for (auto [s, owner] : sprites) {
        const wld::Fragment* sprite = w.resolve(s);
        const auto* ref = sprite ? sprite->get<wld::MeshRef>() : nullptr;
        const wld::Fragment* mf = ref ? w.resolve(ref->mesh) : nullptr;
        if (!mf || !mf->holds<wld::MeshDef>() || !seen.insert(mf).second) continue;
        detail::append_wld_mesh(w, *mf, n, owner, geometry);
        only_old_meshes = only_old_meshes && mf->type == 0x2c;
    }
    // A skeleton can be its own reason to exist: race 127's IVM (the enchanter pet and the aura spawns, also race
    // 600) has no named clips (it plays the wood elf's, ELM, game::animation_source), and its body (global_chr's 0x2C
    // IVM_DMSPRITEDEF and IVMHE00_DMSPRITEDEF) can never show: its one material is masked, its texture all palette
    // index 0. Such a body, all 0x2C meshes with no texel that draws, is dropped, so the model stays the body-less
    // skeleton it was before 0x2C meshes were read (bodiless_skeleton: picked through a sphere, framed by its held
    // items; docs/formats/characters.md). It is kept so the held items can be skinned to R_POINT / L_POINT; with no
    // item dressed the mesh stays empty and draws nothing. Only a static actor without a mesh is an error (build_static_actor).
    if (!geometry.indices.empty() && only_old_meshes && !body_can_show(geometry.materials)) geometry = CharacterMesh{};
    m.vertices = std::move(geometry.vertices);
    m.indices = std::move(geometry.indices);
    m.parts = std::move(geometry.parts);
    m.materials = std::move(geometry.materials);

    // Clips. Codes come from tracks named <code><bone track>, for the model's
    // own bones and for the donor's equivalent bones (donor code + the same
    // suffix). A clip the model has any track for uses only its own tracks;
    // otherwise the whole clip is borrowed. Missing bones keep the rest pose.
    // InitAnimationTracks @0x407800 asks GetAlternateAnimTag for the donor with whether the actor has a
    // TUNIC_POINT dag: the Luclin player models do, and their erudites take the human's clips, not the wood elf's.
    bool tunic_point = false;
    for (const auto& b : m.bone_names)
        if (b.size() > code.size() && b.starts_with(code) && std::string_view(b).substr(code.size()) == "TUNIC_POINT_TRACK")
            tunic_point = true;
    m.animation_donor = game::animation_source(code, tunic_point);
    // A bone's suffix is what follows the first code.size() letters, whatever they are: a few skeletons name a bone
    // with another model's code. South Karana's Halas female (HLF) has HUFBI_L_TRACK, HUFL_POINT_TRACK and
    // HLMHEAD_POINT_TRACK, and by its own code alone its left upper arm took no ELF track and stood out at its rest
    // angle. LanternExtractor matches tracks to bones by position too (SkeletonHierarchy.IsValidSkeleton) and
    // renames these three (CharacterFixer.FixHalasFemale). How the original builds the borrowed track's name is not
    // confirmed (docs/unknowns.md).
    auto bone_suffix = [&](const std::string& bone) {
        return bone.size() > code.size() ? bone.substr(code.size()) : std::string();
    };
    auto owner_code = [&](const std::string& bone) { return std::string_view(bone).substr(0, code.size()); };
    std::vector<std::string> donor_names(n);
    if (!m.animation_donor.empty())
        for (std::size_t i = 0; i < n; ++i)
            if (auto suffix = bone_suffix(m.bone_names[i]); !suffix.empty())
                donor_names[i] = m.animation_donor + suffix;
    // Another skeleton of the same code shares some bone names (the root "WOL_TRACK", points such as
    // "WOLHEAD_POINT_TRACK"): live's wol_v2_chr WOL has an L01 for them, which gave a zone's classic WOL (no L01)
    // a one-frame walk and froze it. A track in another WLD whose own <code>_ACTORDEF has different bones belongs
    // to that model, not this one; a WLD defining the same skeleton (a zone copy of a global model) still lends.
    // The model whose actor is looked for is the one the bone is named by (`owner`): HLF's HUFL_POINT_TRACK is the
    // human female's name, and with the Luclin models on, the Luclin HUF's one-frame tracks for that point (P08, P04,
    // every A and B take) gave HLF clips of its own with that bone alone, and a vendor idled in a T-pose. Such a
    // track outside the model's own WLD is the other model's even where no actor says so (globalhuf_chr2's takes).
    // Only a bone named by another model's code: IKM's TAIL_TRACK names no model, and stays IKM's own.
    std::map<std::pair<const wld::WldFile*, std::string>, bool> rivals;
    auto rival = [&](const TrackLoc* loc, std::string_view owner) {
        if (!loc || loc->wld == &w) return false;
        if (owner != code && game::find_model_code(owner)) return true;
        auto [it, added] = rivals.try_emplace({loc->wld, std::string(owner)}, false);
        if (added)
            if (auto a = actor_wlds().find({loc->wld, std::string(owner)})) {
                const auto* other = actor_skeleton(*loc->wld, a->fragment()->as<wld::ActorDef>());
                std::vector<std::string> names;
                if (other)
                    for (const auto& node : other->nodes) {
                        const auto* f = loc->wld->resolve(node.track);
                        names.push_back(f ? f->name : std::string());
                    }
                it->second = names != m.bone_names;
            }
        return it->second;
    };
    // The donor's tracks likewise, by clip: global_chr's classic ELF shares a few bone names (the root and the HEAD, L,
    // R and SHIELD points) with the Luclin ELF a Luclin model borrows from, and its C10, C11 and T07..T09, which the
    // Luclin ELF has not, lent those few bones and left the rest of the body in the rest pose: a Luclin human, high elf
    // or erudite threw or kicked in a T-pose. A WLD whose own <donor>_ACTORDEF has an equivalent of fewer than half of
    // this model's bones holds another skeleton, and a borrowed clip all of whose tracks are in such WLDs is not lent.
    // Not "all of them": a model and its donor differ by a bone or two (HUF's HAIR_POINT01). A name the two skeletons
    // share is one track, in whichever WLD the name table kept, so a clip with any track of the right skeleton keeps
    // all its tracks, as before.
    std::set<std::string> suffixes;
    for (const auto& b : m.bone_names)
        if (auto suffix = bone_suffix(b); !suffix.empty()) suffixes.insert(std::move(suffix));
    std::map<const wld::WldFile*, bool> donor_rivals;
    auto donor_rival = [&](const TrackLoc* loc) {
        if (!loc || loc->wld == &w) return false;
        auto [it, added] = donor_rivals.try_emplace(loc->wld, false);
        if (added)
            if (auto a = actor_wlds().find({loc->wld, m.animation_donor})) {
                const auto* other = actor_skeleton(*loc->wld, a->fragment()->as<wld::ActorDef>());
                std::size_t shared = 0;
                if (other)
                    for (const auto& node : other->nodes) {
                        const auto* f = loc->wld->resolve(node.track);
                        if (f && f->name.starts_with(m.animation_donor) &&
                            suffixes.contains(f->name.substr(m.animation_donor.size())))
                            ++shared;
                    }
                it->second = shared * 2 < suffixes.size();
            }
        return it->second;
    };
    std::set<std::string> own_codes, donor_codes;
    for (std::size_t i = 0; i < n; ++i) {
        if (const auto* codes = clips_by_bone().find(m.bone_names[i]))
            for (const auto& c : *codes)
                if (!rival(track(std::string(c.view()) + m.bone_names[i]), owner_code(m.bone_names[i])))
                    own_codes.emplace(c.view());
        if (donor_names[i].empty()) continue;
        if (const auto* codes = clips_by_bone().find(donor_names[i]))
            for (const auto& c : *codes) donor_codes.emplace(c.view());
    }
    std::set<std::string> all = own_codes;
    all.insert(donor_codes.begin(), donor_codes.end());
    for (const auto& clip_code : all) {
        bool own = own_codes.contains(clip_code);
        AnimationClip a;
        a.borrowed = !own;
        a.tracks.resize(n);
        bool timed = false, found = false, lent = own;
        // The track the clip's interval comes from (its first timed multi-key track, else its first multi-key one).
        std::size_t timing_keys = 0;
        bool timing_halves = false;
        for (std::size_t i = 0; i < n; ++i) {
            const std::string& name = own ? m.bone_names[i] : donor_names[i];
            const TrackLoc* loc = name.empty() ? nullptr : track(clip_code + name);
            if (own && rival(loc, owner_code(m.bone_names[i]))) loc = nullptr;
            const auto* def = loc ? loc->wld->get<wld::TrackDef>(loc->ref.track) : nullptr;
            if (!def || def->frames.empty()) {
                a.tracks[i] = rest.tracks[i];
                continue;
            }
            found = true;
            if (!own && !donor_rival(loc)) lent = true;
            // Hidden borrowed bones keep the same rest multiplier in both owned and mapped tracks.
            const glm::vec3 multiplier = !own && rest.tracks[i].front().scale.x < 0.1f
                                             ? rest.tracks[i].front().scale : glm::vec3{1.0f};
            if (def->frames.mapped()) {
                a.tracks[i] = AnimationTrack::from_wld(def->frames, multiplier);
            } else {
                a.tracks[i].reserve(def->frames.size());
                for (const auto& f : def->frames) {
                    BonePose p = to_pose(f);
                    p.scale *= multiplier;
                    a.tracks[i].push_back(p);
                }
            }
            if (def->frames.size() > 1) {
                a.frame_count = std::max<std::uint32_t>(a.frame_count, static_cast<std::uint32_t>(def->frames.size()));
                const bool flagged = (loc->ref.flags & 1) && loc->ref.frame_ms > 0;
                if (!timed && (flagged || timing_keys == 0)) {
                    timing_keys = def->frames.size();
                    timing_halves = loc->halves_long;
                }
                if (flagged && !timed) {
                    a.frame_ms = loc->ref.frame_ms;
                    timed = true;
                }
            }
        }
        // EQGraphicsDX9 0x1001b26e: a track of more than 15 keys from an archive opened with the loader byte +0x30
        // (long_track_archives: the Luclin player models) plays at half its interval, so their clips, keyed about
        // twice as densely as the classic ones, run as fast. The original halves per track; the clip has one
        // interval, so a shorter track in a halved clip plays at the halved one too. Floored at 1 ms, where the
        // original's shift would leave 0.
        if (timing_halves && timing_keys > 15) a.frame_ms = std::max<std::uint32_t>(a.frame_ms >> 1, 1);
        if (found && lent) m.clips.emplace(clip_code, std::move(a));
    }
    // Luclin takes: "C01A" (else "C01B") also plays as "C01" when the model
    // has no animated C01 of its own (OpenEQ luclin.rs install_animation_aliases).
    // Clip metadata is copied; AnimationTrack keeps the key payload shared with its take.
    for (char take : {'A', 'B'}) {
        std::vector<std::pair<std::string, AnimationClip>> aliases;
        for (const auto& [c, clip] : m.clips) {
            if (c.size() != 4 || c[3] != take) continue;
            auto base = m.clips.find(c.substr(0, 3));
            if (base == m.clips.end() || (base->second.frame_count <= 1 && clip.frame_count > 1))
                aliases.emplace_back(c.substr(0, 3), clip);
        }
        for (auto& [c, clip] : aliases) m.clips.insert_or_assign(c, std::move(clip));
    }
    // InitAnimationTracks @0x407800 binds a tunic-point model's variants A..H to holding columns 0..7, so a spawn
    // holding something plays its B tracks (held_aliases).
    m.tunic_point = m.find_bone("TUNIC_POINT_TRACK") >= 0;
    if (m.tunic_point)
        for (const auto& [c, clip] : m.clips)
            if (c.size() == 4 && c[3] == 'B' && clip.frame_count > 0) m.held_aliases.emplace(c.substr(0, 3), c);
    m.clips.emplace("", std::move(rest));
    make_classic_riding_clip(m);

    m.measure_wld_bounds();
    return m;
}

void CharacterModel::measure_wld_bounds() {
    hover.reset();
    bounds_min = bounds_max = glm::vec3(0.0f);
    if (vertices.empty()) return;

    // WLD vertices are rigidly bound to one bone. Preserve the rest box for previews and tools.
    std::vector<glm::mat4> world;
    const auto point = [&](const SkinnedVertex& v) {
        return glm::vec3(world[v.bones[0]] * glm::vec4(v.position, 1.0f));
    };
    const auto& rest = clips.at("");
    sample(rest, 0.0f, false, world);
    bounds_min = bounds_max = point(vertices.front());
    for (const auto& v : vertices) {
        const glm::vec3 p = point(v);
        bounds_min = glm::min(bounds_min, p);
        bounds_max = glm::max(bounds_max, p);
    }

    // Drixies hover entirely above their rest box. Keep ordinary stances on the rest top, and
    // give a hovering body a fixed top from its standing pose so the plate never bobs with the wings.
    const auto& stand = first_clip({"P01", "O01"});
    if (&stand == &rest) return;
    sample(stand, 0.0f, false, world);
    float top = bounds_max.z;
    for (const auto& v : vertices) {
        const float z = point(v).z;
        if (!(z > bounds_max.z)) return;
        top = std::max(top, z);
    }

    // Both picking and culling need a conservative sphere before the current pose is available.
    const auto limits = bone_reach(*this);
    float reach = 0.0f;
    for (const auto& v : vertices) {
        const auto& limit = limits[v.bones[0]];
        reach = std::max(reach, limit.x + limit.y * glm::length(v.position));
    }
    hover = HoverBounds{top, reach};
}

// An actor drawn by a plain DMSprite (no skeleton): the ships and boats of the character archives (BOAT, SHIP,
// LAUNCH ...), a simple actor in the graphics DLL. One bone at rest carries the whole mesh; there are no clips.
CharacterModel CharacterLibrary::build_static_actor(const std::string& code, const wld::WldFile& w,
                                                    const wld::ActorDef& actor) const {
    const wld::Fragment* mf = nullptr;
    for (wld::Ref r : actor.sprites) {
        const wld::Fragment* sprite = w.resolve(r);
        const auto* ref = sprite ? sprite->get<wld::MeshRef>() : nullptr;
        const wld::Fragment* f = ref ? w.resolve(ref->mesh) : nullptr;
        if (f && f->holds<wld::MeshDef>()) {
            mf = f;
            break;
        }
    }
    if (!mf) throw std::runtime_error("neither a skeletal nor a mesh actor");
    CharacterModel m;
    m.code = code;
    m.source = w.label();
    m.luclin = is_luclin_archive(lower(w.label().substr(0, w.label().find(':'))));
    m.parents = {-1};
    m.order = {0};
    m.bone_names = {std::string()};
    CharacterMesh geometry;
    detail::append_wld_mesh(w, *mf, 1, 0, geometry);
    m.vertices = std::move(geometry.vertices);
    m.indices = std::move(geometry.indices);
    m.parts = std::move(geometry.parts);
    m.materials = std::move(geometry.materials);
    if (m.indices.empty()) throw std::runtime_error("no visible mesh");
    AnimationClip rest;
    rest.tracks.assign(1, {BonePose{}});
    m.clips.emplace("", std::move(rest));
    glm::vec3 lo(std::numeric_limits<float>::max()), hi(std::numeric_limits<float>::lowest());
    for (const auto& v : m.vertices) {
        lo = glm::min(lo, v.position);
        hi = glm::max(hi, v.position);
    }
    m.bounds_min = lo;
    m.bounds_max = hi;
    m.bounding_radius = glm::length(glm::max(glm::abs(lo), glm::abs(hi)));
    return m;
}

} // namespace hailstone::assets
