#include "render/actor_lamps.h"

#include "render/scene_lighting.h"

#include <algorithm>
#include <cmath>

namespace hailstone::render {

namespace {

// shaders/lighting.glsl to_linear, one channel.
float channel_to_linear(float c) {
    constexpr float kLinearKnee = 0.04045f, kLinearSlope = 12.92f, kOffset = 0.055f, kGamma = 2.4f;
    c = std::max(c, 0.0f);
    return c > kLinearKnee ? std::pow((c + kOffset) / (1.0f + kOffset), kGamma) : c / kLinearSlope;
}

// shaders/lighting.glsl baked_to_linear: most of it scales the colour by its grey's conversion, a share converts
// channel by channel.
glm::vec3 baked_to_linear(glm::vec3 c) {
    constexpr glm::vec3 kLuma(0.2126f, 0.7152f, 0.0722f);
    constexpr float kMinGrey = 1e-4f, kKept = 0.7f;
    c = glm::max(c, glm::vec3(0.0f));
    const float y = glm::dot(c, kLuma);
    const glm::vec3 kept = c * (channel_to_linear(y) / std::max(y, kMinGrey));
    const glm::vec3 each(channel_to_linear(c.r), channel_to_linear(c.g), channel_to_linear(c.b));
    return glm::mix(each, kept, kKept);
}

// Each harmonic's order (actor_lamp_basis's order: one of order 0, three of 1, five of 2).
constexpr std::array<std::size_t, kActorLampHarmonics> kOrder{0, 1, 1, 1, 2, 2, 2, 2, 2};

// Lamp `color` (actor_lamp_linear), `d` from the root (`dist2` that squared) inside radius `r`, at `share` of it,
// into the sum: its light at the root times local_lamps' wrapped facing, as harmonics (actor_lamp_zonal).
void add_to_sum(ActorLampRecord& record, const glm::vec3& color, const glm::vec3& d, float dist2, float r,
                float share) {
    if (!(dist2 < r * r) || !(share > 0.0f)) return; // local_lamps: dist2 >= lit.a adds nothing
    constexpr float kMinDist2 = 1e-6f;               // modern_light_facing's
    static constexpr std::array<float, 3> kZonal = actor_lamp_zonal(kActorLampWrap);
    const glm::vec3 to_lamp = d / std::sqrt(std::max(dist2, kMinDist2));
    const glm::vec3 light = color * (actor_lamp_pool(dist2, r) * share);
    const auto basis = actor_lamp_basis(to_lamp);
    for (std::size_t h = 0; h < kActorLampHarmonics; ++h)
        record.harmonics[h] += glm::vec4(light * (basis[h] * kZonal[kOrder[h]]), 0.0f);
}

} // namespace

glm::vec3 actor_lamp_linear(const glm::vec3& color, float strength) {
    constexpr float kModernScale = 2.5f; // lighting.glsl modern_light_linear
    return baked_to_linear(color * strength) * kModernScale;
}

float lamp_flicker(std::uint32_t index, const glm::vec3& color, float seconds) {
    if (color.r < color.b * 1.3f || color.r < 0.2f) return 1.0f;
    const float t = seconds * 7.0f + static_cast<float>(index) * 17.31f;
    const float f = std::sin(t) * 0.5f + std::sin(t * 2.37f + 1.3f) * 0.3f + std::sin(t * 5.11f + 2.1f) * 0.2f;
    return 1.0f - 0.06f * (f + 1.0f);
}

std::vector<glm::vec4> actor_lamp_constants(std::span<const assets::PointLight> lights, const SceneLighting& lighting) {
    std::vector<glm::vec4> out(kMaxSceneLights + 2 * std::max<std::size_t>(lights.size(), 1), glm::vec4(0.0f));
    for (std::size_t i = 0; i < kMaxSceneLights; ++i)
        out[i] = glm::vec4(actor_lamp_linear(glm::vec3(lighting.lights[i].color), 1.0f), 0.0f);
    for (std::size_t i = 0; i < lights.size(); ++i) {
        const float r = lights[i].radius;
        out[kMaxSceneLights + 2 * i] =
            glm::vec4(baked_to_linear(lights[i].color),
                      lamp_flicker(static_cast<std::uint32_t>(i), lights[i].color, lighting.time.x));
        out[kMaxSceneLights + 2 * i + 1] =
            glm::vec4(actor_lamp_linear(lights[i].color, lighting.vision.w), r > 0.0f ? r * r : 0.0f);
    }
    return out;
}

float actor_lamp_pool(float d2, float r) {
    constexpr float kCoreShare = 0.2f, kMinCore = 8.0f, kMaxCore = 16.0f;
    const float window = 1.0f - std::min(d2 / (r * r), 1.0f);
    const float core = std::clamp(r * kCoreShare, kMinCore, kMaxCore);
    return window * core * core / (core * core + d2);
}

std::array<float, kActorLampHarmonics> actor_lamp_basis(const glm::vec3& d) {
    constexpr float kY00 = 0.282095f, kY1 = 0.488603f, kY2Cross = 1.092548f, kY20 = 0.315392f, kY22 = 0.546274f;
    return {kY00,
            kY1 * d.y,
            kY1 * d.z,
            kY1 * d.x,
            kY2Cross * d.x * d.y,
            kY2Cross * d.y * d.z,
            kY20 * (3.0f * d.z * d.z - 1.0f),
            kY2Cross * d.x * d.z,
            kY22 * (d.x * d.x - d.y * d.y)};
}

float actor_lamp_listed_share(float distance, float radius) {
    if (!(radius > 0.0f)) return 0.0f;
    const float radii = distance / radius;
    return std::clamp((kActorLampNearRadii + kActorLampFadeRadii - radii) / kActorLampFadeRadii, 0.0f, 1.0f);
}

glm::vec3 actor_lamp_far_at(const ActorLampRecord& record, const glm::vec3& n) {
    const auto basis = actor_lamp_basis(n);
    glm::vec3 light(0.0f);
    for (std::size_t h = 0; h < kActorLampHarmonics; ++h) light += glm::vec3(record.harmonics[h]) * basis[h];
    return glm::max(light, glm::vec3(0.0f)); // as the shader: no ringing below 0
}

bool actor_lamp_records_apply(ActorLampLight mode, bool grid, const SceneLighting& lighting) {
    return mode == ActorLampLight::Fast && grid && !(lighting.params.x < 0.5f) && lighting.vision.w > 0.0f;
}

ActorLampScene actor_lamp_scene(const LightGrid& grid, std::span<const assets::PointLight> lights,
                                std::span<const glm::vec3> linear, std::span<const std::uint32_t> shadowed,
                                const SceneLighting& lighting) {
    ActorLampScene scene;
    scene.grid = &grid;
    scene.lights = lights;
    scene.linear = linear;
    scene.shadowed = shadowed;
    scene.camera = glm::vec3(lighting.camera);
    scene.camera_reach = lighting.carried.z;
    return scene;
}

void ActorLampCounts::add(const ActorLampCounts& o) {
    characters += o.characters;
    refused += o.refused;
    summed += o.summed;
    faded += o.faded;
    nearby += o.nearby;
    shadowed += o.shadowed;
}

std::span<const glm::vec3> ActorLampSum::linear_colors(std::span<const assets::PointLight> lights, float strength) {
    // Worked out again when the strength or any lamp's colour differs from what they were made of: a new zone's
    // lights can lie at the old one's address in the same number, so the address alone does not tell.
    const bool same = strength == linear_strength_ && lights.size() == colors_.size() &&
                      std::equal(lights.begin(), lights.end(), colors_.begin(),
                                 [](const assets::PointLight& l, const glm::vec3& c) { return l.color == c; });
    if (!same) {
        colors_.resize(lights.size());
        linear_.resize(lights.size());
        for (std::size_t i = 0; i < lights.size(); ++i) {
            colors_[i] = lights[i].color;
            linear_[i] = actor_lamp_linear(lights[i].color, strength);
        }
        linear_strength_ = strength;
    }
    return linear_;
}

bool ActorLampSum::build(const ActorLampScene& scene, const glm::vec3& root, float radius,
                         std::uint32_t bone_offset, ActorLampRecord& out, ActorLampCounts& counts) {
    out = ActorLampRecord{};
    out.header.x = bone_offset;
    if (!(radius > 0.0f) || !std::isfinite(radius) || !scene.grid || scene.linear.size() != scene.lights.size()) {
        ++counts.refused;
        return false;
    }
    if (seen_.size() != scene.lights.size()) seen_.assign(scene.lights.size(), 0u);
    if (++call_ == 0) { // wrapped: every mark would look current
        std::fill(seen_.begin(), seen_.end(), 0u);
        call_ = 1;
    }
    listed_.clear();
    ActorLampCounts mine;
    const auto consider = [&](std::uint32_t index) {
        const assets::PointLight& lamp = scene.lights[index];
        const float r = lamp.radius;
        if (!(r > 0.0f)) return;
        // local_lamps' reach: a lamp too far from the camera lights no pixel.
        const glm::vec3 eye = lamp.position - scene.camera;
        const float reach = scene.camera_reach + r;
        if (glm::dot(eye, eye) > reach * reach) return;
        const glm::vec3 d = lamp.position - root;
        const float dist2 = glm::dot(d, d), dist = std::sqrt(dist2);
        if (!(dist < r + radius)) return; // reaches no part of it
        const bool shadowed =
            std::find(scene.shadowed.begin(), scene.shadowed.end(), index) != scene.shadowed.end();
        if (shadowed) {
            listed_.push_back({index, 1.0f, -1.0f});
            ++mine.shadowed;
            return;
        }
        const float share = actor_lamp_listed_share(dist, radius);
        if (share > 0.0f) listed_.push_back({index, share, dist});
        add_to_sum(out, scene.linear[index], d, dist2, r, 1.0f - share);
        if (share >= 1.0f) ++mine.nearby;
        else if (share > 0.0f) ++mine.faded;
        else ++mine.summed;
    };
    scene.grid->lists_in(root - glm::vec3(radius), root + glm::vec3(radius), [&](std::span<const std::uint32_t> list) {
        for (std::uint32_t index : list) {
            if (index >= scene.lights.size() || seen_[index] == call_) continue;
            seen_[index] = call_;
            consider(index);
        }
    });
    if (mine.shadowed > kActorLampListed) {
        ++counts.refused;
        return false;
    }
    std::sort(listed_.begin(), listed_.end(), [](const Listed& a, const Listed& b) {
        return a.order != b.order ? a.order < b.order : a.lamp < b.lamp;
    });
    // Near lamps past the list's length go into the sum whole.
    for (std::size_t i = kActorLampListed; i < listed_.size(); ++i) {
        const Listed& extra = listed_[i];
        const assets::PointLight& lamp = scene.lights[extra.lamp];
        const glm::vec3 d = lamp.position - root;
        add_to_sum(out, scene.linear[extra.lamp], d, glm::dot(d, d), lamp.radius, extra.share);
    }
    const std::size_t count = std::min<std::size_t>(listed_.size(), kActorLampListed);
    for (std::size_t i = 0; i < count; ++i) {
        out.lamps[i / 4][static_cast<int>(i % 4)] = listed_[i].lamp;
        out.shares[i / 4][static_cast<int>(i % 4)] = listed_[i].share;
    }
    out.header.y = static_cast<std::uint32_t>(count);
    mine.characters = 1;
    counts.add(mine);
    return true;
}

} // namespace hailstone::render
