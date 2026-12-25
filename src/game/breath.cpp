#include "game/breath.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iterator>

#include "net/zone_packets.h"

namespace hailstone::game {

namespace {

// A small integer mix (splitmix32's finaliser), so each spawn's rhythm is its own and the same every run.
std::uint32_t mix(std::uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

float unit(std::uint32_t x) { return static_cast<float>(mix(x) >> 8) / static_cast<float>(1U << 24); } // [0, 1)

} // namespace

bool breathes(std::uint32_t body_type) {
    switch (body_type) {
    case 1:  // humanoid (players too)
    case 2:  // lycanthrope
    case 4:  // giant
    case 9:  // bane giant
    case 10: // bane Coldain
    case 20: // Luggald
    case 21: // animal
    case 23: // monster
    case 26: // dragon
    case 29: // puff dragon
    case 30: // bane dragon
        return true;
    default:
        return false;
    }
}

bool cold_zone(std::string_view short_name) {
    auto same = [&](std::string_view cold) {
        return cold.size() == short_name.size() &&
               std::equal(cold.begin(), cold.end(), short_name.begin(), [](char a, char b) {
                   return a == std::tolower(static_cast<unsigned char>(b));
               });
    };
    return std::any_of(std::begin(kColdZones), std::end(kColdZones), same);
}

bool breathing_now(std::uint32_t body_type, bool corpse, std::uint32_t stand_state) {
    return !corpse && stand_state != net::kStandLying && breathes(body_type);
}

assets::EmitterDefinition breath_definition(const assets::EmitterDefinition& mist) {
    assets::EmitterDefinition d = mist; // its texture, colour, blending and spin
    d.name = "Breath";
    d.duration = -0.45f; // negative: this long whatever the caller asks
    d.lifetime = 1.6f;
    d.delay = 0.0f;
    d.initial_count = 3;
    d.per_tick = 3;
    d.ticks_per_second = 12.0f;
    d.capacity = 0;
    d.fade_in = 0.2f;
    d.fade_out = 1.0f;
    d.grow = 0.8f;
    d.shrink = 0.0f;
    d.shrink_x = d.shrink_y = 0.0f;
    // Fewer particles than the blade's steady mist, each a little stronger.
    d.max_opacity = std::max(mist.max_opacity, 0.2f);
    d.shape = 1;
    d.shape_size = glm::vec3(0.15f);
    d.offset = glm::vec3(0.0f);
    d.angle1 = d.angle2 = 0.0f;
    d.width = mist.width * 0.7f;
    d.width_end = mist.width_end * 0.7f;
    d.height_start = mist.height_start * 0.7f;
    d.height_end = mist.height_end * 0.7f;
    d.bone_orientation = 1;  // the mouth point's axes
    d.follow_attachment = 0; // breathed out, the puff stays in the air
    d.actor_scales_size = d.actor_scales_offsets = 1;
    d.motion = {};
    d.motion[0] = {0.8f, 1.6f, -0.8f}; // out of the mouth, slowing
    d.motion[1] = {-0.1f, 0.1f, 0.0f};
    d.motion[2] = {-0.1f, 0.1f, 0.0f};
    d.motion[3] = {0.1f, 0.3f, 0.0f};  // spreading
    d.gravity = -0.25f;                // warm: it rises a little
    d.wind_x = 0.0f;
    return d;
}

float breath_mouth_drop(std::string_view mouth_bone, bool ini_z_offset) {
    constexpr std::string_view kHeadPoint = "HEAD_POINT_TRACK";
    if (ini_z_offset || mouth_bone.size() != 3 + kHeadPoint.size() || !mouth_bone.ends_with(kHeadPoint)) return 0.0f;
    const std::string_view code = mouth_bone.substr(0, 3);
    if (code == "HUM") return -0.45f;
    if (code == "HUF") return -0.4f;
    return 0.0f;
}

std::optional<std::size_t> find_breath_mist(std::span<const assets::EmitterDefinition> definitions) {
    for (const auto name : kBreathMistNames)
        for (std::size_t i = 0; i < definitions.size(); ++i)
            if (definitions[i].name == name) return i;
    return std::nullopt;
}

float Breathing::length(std::uint32_t id, std::uint32_t breath, bool hurried) {
    const float lo = hurried ? kBreathHurriedMin : kBreathCalmMin, hi = hurried ? kBreathHurriedMax : kBreathCalmMax;
    return lo + (hi - lo) * unit(id * 2654435761U + breath);
}

float Breathing::strength(std::uint32_t id, std::uint32_t breath) {
    // The mean of two draws: most breaths near the middle, now and then a faint or a deep one.
    const std::uint32_t seed = id * 2246822519U + breath * 3266489917U;
    const float t = (unit(seed) + unit(seed ^ 0x9e3779b9U)) * 0.5f;
    return kBreathWeakest + (kBreathStrongest - kBreathWeakest) * t;
}

std::span<const Breath> Breathing::step(float dt, bool cold, std::span<const Breather> near) {
    due_.clear();
    if (!cold) {
        rhythm_.clear();
        return due_;
    }
    picked_.clear();
    for (const auto& b : near)
        if (b.distance <= kBreathRange && std::isfinite(b.distance)) picked_.push_back(b);
    std::sort(picked_.begin(), picked_.end(), [](const Breather& a, const Breather& b) {
        return a.distance != b.distance ? a.distance < b.distance : a.id < b.id;
    });
    if (picked_.size() > kMaxBreathers) picked_.resize(kMaxBreathers);
    for (auto& kv : rhythm_) kv.second.seen = false;
    const float step = std::max(dt, 0.0f);
    for (const auto& b : picked_) {
        auto [it, added] = rhythm_.try_emplace(b.id);
        Rhythm& r = it->second;
        r.seen = true;
        if (added) {
            r.last = b.position;
            r.until = unit(b.id) * kBreathCalmMax;
            continue;
        }
        if (step > 0.0f) {
            const float moved = glm::length(glm::vec2(b.position - r.last)) / step;
            // Eased over about half a second, so a stop between two updates does not count as standing.
            const float k = std::min(step / 0.5f, 1.0f);
            r.speed += (std::isfinite(moved) ? moved - r.speed : 0.0f) * k;
        }
        r.last = b.position;
        r.until -= step;
        if (r.until > 0.0f) continue;
        due_.push_back({b.id, strength(b.id, r.breaths)});
        const float next = length(b.id, r.breaths++, r.speed >= kBreathHurriedSpeed);
        r.until = next; // never sooner than the shortest breath, whatever the frame
    }
    std::erase_if(rhythm_, [](const auto& kv) { return !kv.second.seen; });
    return due_;
}

void Breathing::clear() {
    rhythm_.clear();
    due_.clear();
    picked_.clear();
}

} // namespace hailstone::game
