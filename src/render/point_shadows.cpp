#include "render/point_shadows.h"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "assets/model.h"
#include "assets/texture.h"
#include "render/material_state.h"
#include "render/scene_lighting.h"

namespace hailstone::render {

namespace {

// How much a light lights round the camera: its brightness and reach over its distance (to its sphere).
template <class Light> float light_score(const Light& l, const glm::vec3& camera) {
    float luma = glm::dot(l.color, glm::vec3(0.2126f, 0.7152f, 0.0722f));
    float gap = std::max(glm::length(l.position - camera) - l.radius, 0.0f);
    return luma * l.radius / (gap + 40.0f);
}

// 1 near, 0 at kPointShadowRange (to the light's sphere).
float range_fade(const glm::vec3& position, float radius, const glm::vec3& camera) {
    float gap = std::max(glm::length(position - camera) - radius, 0.0f);
    float x = std::clamp((gap - 0.75f * kPointShadowRange) / (0.25f * kPointShadowRange), 0.0f, 1.0f);
    return 1.0f - x * x * (3.0f - 2.0f * x);
}

// Whether a light can have a shadow from `camera`: large enough that its cube holds more than the near cut, and in
// range.
bool shadowable(const glm::vec3& position, float radius, const glm::vec3& camera) {
    return radius > kPointShadowNear * 2.0f && glm::length(position - camera) - radius <= kPointShadowRange;
}

} // namespace

PointShadowTexel point_shadow_face(const glm::vec3& d) {
    glm::vec3 a = glm::abs(d);
    PointShadowTexel out;
    if (a.x >= a.y && a.x >= a.z) {
        out.face = d.x >= 0.0f ? 0u : 1u;
        out.ndc = glm::vec2(d.y, d.z) / std::max(a.x, 1e-6f);
    } else if (a.y >= a.z) {
        out.face = d.y >= 0.0f ? 2u : 3u;
        out.ndc = glm::vec2(d.x, d.z) / std::max(a.y, 1e-6f);
    } else {
        out.face = d.z >= 0.0f ? 4u : 5u;
        out.ndc = glm::vec2(d.x, d.y) / std::max(a.z, 1e-6f);
    }
    out.ndc *= kPointShadowFaceScale;
    return out;
}

std::uint32_t point_shadow_faces(const glm::vec3& light, const glm::vec3& box_min, const glm::vec3& box_max) {
    // point_shadow_clip in lighting.glsl: both transverse coordinates, times the face scale, must fit
    // within the distance along the face. Use the nearest transverse and farthest axial bounds.
    const glm::vec3 lo = box_min - light, hi = box_max - light;
    const glm::vec3 nearest = glm::max(glm::max(lo, -hi), glm::vec3(0.0f)) * kPointShadowFaceScale;
    std::uint32_t mask = 0;
    for (int axis = 0; axis < 3; ++axis) {
        const float edge = std::max(nearest[(axis + 1) % 3], nearest[(axis + 2) % 3]);
        if (hi[axis] > 0 && hi[axis] >= edge) mask |= 1u << (2 * axis);
        if (lo[axis] < 0 && -lo[axis] >= edge) mask |= 2u << (2 * axis);
    }
    return mask;
}

bool box_reaches_face(const glm::vec3& light, std::uint32_t face, const glm::vec3& box_min, const glm::vec3& box_max) {
    return (point_shadow_faces(light, box_min, box_max) & (1u << face)) != 0;
}

std::uint32_t point_shadow_faces(const glm::vec3& light, const glm::vec3& center, float radius) {
    const glm::vec3 d = center - light;
    const glm::vec3 nearest = glm::max(glm::abs(d) - radius, glm::vec3(0.0f)) * kPointShadowFaceScale;
    std::uint32_t faces = 0;
    // The largest forward extent must cover the smallest possible transverse extents on both axes.
    // Match the vertex projection, including the guard band used for filtered lookups at a seam.
    for (int axis = 0; axis < 3; ++axis) {
        const float side = std::max(nearest[(axis + 1) % 3], nearest[(axis + 2) % 3]);
        if (radius + d[axis] >= side) faces |= 1u << (2 * axis);
        if (radius - d[axis] >= side) faces |= 1u << (2 * axis + 1);
    }
    return faces;
}

DynamicShadowSlots dynamic_shadow_slots(std::uint32_t slots) {
    DynamicShadowSlots out;
    out.carried = slots >= 3 ? 1u : 0u;
    out.spells = slots >= 7 ? 2u : slots >= 5 ? 1u : 0u;
    return out;
}

bool same_shadow_alpha(const assets::Image& a, const assets::Image& b) {
    // WLD animations can change just the paint. Authored mip chains may differ even with identical level zero.
    if (a.format != b.format || !a.width || !a.height || a.width != b.width || a.height != b.height ||
        a.mips.size() != 1 || b.mips.size() != 1 ||
        a.mips.front().size() != b.mips.front().size()) return false;
    if (a.format == assets::PixelFormat::BC1) {
        // Qeynos has BC1 animations with identical punch-through masks. Let the decoder handle the two palette
        // modes and partial blocks. Bound the temporary images to 1 MiB each while preparing the zone.
        if (std::uint64_t{a.width} * a.height > 512 * 512 ||
            a.mips.front().size() != assets::mip_size(a.format, a.width, a.height)) return false;
        return same_shadow_alpha(assets::to_rgba8(a), assets::to_rgba8(b));
    }
    if (a.format != assets::PixelFormat::RGBA8 ||
        a.mips.front().size() != assets::mip_size(a.format, a.width, a.height)) return false;
    for (std::size_t i = 3; i < a.mips.front().size(); i += 4)
        if (a.mips.front()[i] != b.mips.front()[i]) return false;
    return true;
}

bool ShadowCutout::changed(std::uint64_t before_ms, std::uint64_t now_ms) const {
    return texture_frame(before_ms, delay_ms, frames) != texture_frame(now_ms, delay_ms, frames);
}

void PointShadows::mark_built(std::uint32_t slot, std::uint64_t texture_ms, std::span<const ShadowCutout> cutouts,
                              std::span<const PointShadowChunk> moving) {
    auto& s = slots_[slot];
    s.built = true;
    s.texture_ms = texture_ms;
    s.cutouts.assign(cutouts.begin(), cutouts.end());
    s.moving.assign(moving.begin(), moving.end());
}

std::optional<std::uint32_t> PointShadows::cutout_refresh(std::uint64_t texture_ms, std::size_t scheduled) {
    if (scheduled >= kPointShadowBuildsPerFrame) return std::nullopt;
    for (std::uint32_t i = 0; i < slot_count(); ++i) {
        const auto slot = (refresh_from_ + i) % slot_count();
        const auto& s = slots_[slot];
        if (!s.built) continue;
        for (const auto& cutout : s.cutouts) {
            if (!cutout.changed(s.texture_ms, texture_ms)) continue;
            refresh_from_ = slot + 1;
            return slot;
        }
    }
    return std::nullopt;
}

void PointShadows::resize(std::uint32_t slots) {
    refresh_from_ = 0;
    keys_.clear();
    total_ = std::min(slots, kMaxPointShadows);
    DynamicShadowSlots dynamic = dynamic_shadow_slots(total_);
    carried_slots_ = dynamic.carried;
    slots_.assign(total_ - dynamic.carried - dynamic.spells, Slot{});
    dynamic_.assign(dynamic.carried + dynamic.spells, DynamicSlot{});
}

void PointShadows::reset() {
    refresh_from_ = 0;
    keys_.clear();
    for (Slot& s : slots_) s = Slot{};
    for (DynamicSlot& s : dynamic_) s = DynamicSlot{};
}

void PointShadows::refresh_lamps(std::span<const assets::PointLight> lights, std::size_t first_changed) {
    keys_ = point_shadow_keys(lights);
    for (Slot& s : slots_)
        if (s.light >= 0 && static_cast<std::size_t>(s.light) >= first_changed) s = Slot{};
}

void PointShadows::set_dynamic(const DynamicShadowLights& lights, const glm::vec3& camera) {
    for (DynamicSlot& s : dynamic_) s = DynamicSlot{};
    auto take = [&](DynamicSlot& s, const game::LightSource& l) {
        s.used = true;
        s.position = l.position;
        s.radius = l.radius;
        s.strength = range_fade(l.position, l.radius, camera);
    };
    // The carried light: its carrier's body is all round it, and would black out the world.
    if (carried_slots_ > 0 && lights.carried && shadowable(lights.carried->position, lights.carried->radius, camera)) {
        take(dynamic_[0], *lights.carried);
        dynamic_[0].skip_spawn = lights.carrier;
    }
    // The spells' brightest. They have no identity from frame to frame (an effect's emitters merge and part), and need
    // none: each cube is drawn anew. Who cast them is not known here, so the characters the light lies within (the
    // caster's hands, the target's body) are left out instead.
    // At most two spell slots. Keep every light in the scene, but never draw a second cube
    // that tag_shadowed_lights would skip in favour of the first.
    for (std::size_t i = carried_slots_; i < dynamic_.size(); ++i) {
        const game::LightSource* best = nullptr;
        float score = 0.0f;
        for (const auto& l : lights.spells) {
            if (!shadowable(l.position, l.radius, camera)) continue;
            const float value = game::effect_light_score(l, camera);
            if (!(value > score)) continue;
            if (std::any_of(dynamic_.begin(), dynamic_.end(), [&](const DynamicSlot& slot) {
                    return slot.used && same_shadow_light(glm::vec4(slot.position, slot.radius),
                                                          glm::vec4(l.position, l.radius));
                })) continue;
            best = &l;
            score = value;
        }
        if (!best) break;
        DynamicSlot& s = dynamic_[i];
        take(s, *best);
        s.skip_around = true;
    }
}

bool same_shadow_light(const glm::vec4& a, const glm::vec4& b) {
    const glm::vec3 d = glm::vec3(a) - glm::vec3(b);
    return glm::dot(d, d) <= 0.01f && std::abs(a.w - b.w) <= 0.01f;
}

float point_shadow_key(std::span<const assets::PointLight> lights, std::size_t light) {
    const glm::vec4 l(lights[light].position, lights[light].radius);
    for (std::size_t j = 0; j < light; ++j)
        if (same_shadow_light(glm::vec4(lights[j].position, lights[j].radius), l)) return static_cast<float>(j + 1);
    return static_cast<float>(light + 1);
}

std::vector<float> point_shadow_keys(std::span<const assets::PointLight> lights) {
    // point_shadow_key for each, without comparing every pair: lights the same to the shadows lie within a tenth of
    // a unit in x, so only the lights near in x (sorted) are compared.
    std::vector<float> keys(lights.size());
    std::vector<std::size_t> order(lights.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::sort(order.begin(), order.end(),
              [&](std::size_t a, std::size_t b) { return lights[a].position.x < lights[b].position.x; });
    constexpr float kReach = 0.11f; // a little past the tenth, for the rounding of the squared distance
    for (std::size_t k = 0; k < order.size(); ++k) {
        const std::size_t i = order[k];
        const glm::vec4 l(lights[i].position, lights[i].radius);
        std::size_t first = i;
        for (std::size_t m = k; m-- > 0 && lights[order[m]].position.x >= l.x - kReach;)
            if (order[m] < first && same_shadow_light(glm::vec4(lights[order[m]].position, lights[order[m]].radius), l))
                first = order[m];
        for (std::size_t m = k + 1; m < order.size() && lights[order[m]].position.x <= l.x + kReach; ++m)
            if (order[m] < first && same_shadow_light(glm::vec4(lights[order[m]].position, lights[order[m]].radius), l))
                first = order[m];
        keys[i] = static_cast<float>(first + 1);
    }
    return keys;
}

std::vector<std::uint32_t> PointShadows::update(std::span<const assets::PointLight> lights, const glm::vec3& camera,
                                                float dt, const Daylight& sky) {
    // zone.frag still counts the baked contribution when the pools are off. Only when both
    // multipliers vanish can the static cubes go away. Leave the grid and moving slots alone.
    if (sky.lamp_light == 0.0f && sky.baked_lamps == 0.0f) lights = {};
    return update(lights, camera, dt);
}

std::vector<std::uint32_t> PointShadows::update(std::span<const assets::PointLight> lights, const glm::vec3& camera,
                                                float dt) {
    std::vector<std::uint32_t> builds;
    if (slots_.empty()) return builds;
    if (keys_.size() != lights.size()) {
        keys_ = point_shadow_keys(lights);
        for (Slot& s : slots_) s = Slot{};
    }
    // Keep at most eight distinct keys, best first. Lights at the same spot retain their own colours in
    // the scene, but only their brightest score competes for a cube. Preserve the chosen cube's origin.
    struct Candidate { int light; float key; float score; };
    std::array<Candidate, kMaxPointShadows> best{};
    std::size_t keep = 0;
    for (std::size_t i = 0; i < lights.size(); ++i) {
        const auto& l = lights[i];
        if (!shadowable(l.position, l.radius, camera)) continue;
        Candidate c{static_cast<int>(i), keys_[i], light_score(l, camera)};
        for (const Slot& s : slots_)
            if (s.light >= 0 && keys_[static_cast<std::size_t>(s.light)] == c.key) {
                c.light = s.light;
                c.score *= 1.5f;
                break;
            }
        if (keep == slots_.size() && c.score <= best[keep - 1].score) continue;
        std::size_t pos = 0;
        while (pos < keep && best[pos].key != c.key) ++pos;
        if (pos < keep) {
            if (c.score <= best[pos].score) continue;
            c.light = best[pos].light;
        } else if (keep < slots_.size()) {
            ++keep;
        } else {
            --pos; // displace the last entry
        }
        while (pos > 0 && c.score > best[pos - 1].score) {
            best[pos] = best[pos - 1];
            --pos;
        }
        best[pos] = c;
    }
    const std::span<const Candidate> candidates(best.data(), keep);
    // Slots whose light is no longer chosen are freed; the chosen lights without a slot take the free ones.
    for (Slot& s : slots_)
        if (s.light >= 0 && std::none_of(candidates.begin(), candidates.end(),
                                         [&](const Candidate& c) { return c.light == s.light; }))
            s = Slot{};
    for (const Candidate& c : candidates) {
        if (std::any_of(slots_.begin(), slots_.end(), [&](const Slot& s) { return s.light == c.light; })) continue;
        for (Slot& s : slots_)
            if (s.light < 0) {
                s = Slot{};
                s.light = c.light;
                break;
            }
    }
    // The cubes to draw: the unbuilt slots, nearest light first.
    for (std::uint32_t i = 0; i < slots_.size(); ++i)
        if (slots_[i].light >= 0 && !slots_[i].built) builds.push_back(i);
    std::sort(builds.begin(), builds.end(), [&](std::uint32_t a, std::uint32_t b) {
        return glm::length(lights[static_cast<std::size_t>(slots_[a].light)].position - camera) <
               glm::length(lights[static_cast<std::size_t>(slots_[b].light)].position - camera);
    });
    if (builds.size() > kPointShadowBuildsPerFrame) builds.resize(kPointShadowBuildsPerFrame);
    // A built shadow fades in over a quarter second, so a cube arriving does not pop.
    for (Slot& s : slots_)
        s.strength = s.built ? std::min(s.strength + dt * 4.0f, 1.0f) : 0.0f;
    return builds;
}

PointShadowReach PointShadows::caster_reach(std::span<const assets::PointLight> lights) const {
    PointShadowReach reach;
    for (const auto& s : slots_) {
        if (!s.built || s.light < 0 || static_cast<std::size_t>(s.light) >= lights.size()) continue;
        const auto& l = lights[static_cast<std::size_t>(s.light)];
        reach.spheres[reach.count++] = glm::vec4(l.position, l.radius);
    }
    for (const auto& d : dynamic_)
        if (d.used) reach.spheres[reach.count++] = glm::vec4(d.position, d.radius);
    return reach;
}

bool PointShadowReach::reaches(const glm::vec3& center, float radius) const {
    for (std::size_t i = 0; i < count; ++i) {
        const glm::vec3 delta = glm::vec3(spheres[i]) - center;
        const float limit = spheres[i].w + radius;
        if (glm::dot(delta, delta) <= limit * limit) return true;
    }
    return false;
}

void PointShadows::apply(SceneLighting& lighting, std::span<const assets::PointLight> lights, const glm::vec3& camera,
                         std::uint32_t size) const {
    std::uint32_t n = 0;
    for (std::uint32_t i = 0; i < slots_.size(); ++i) {
        const Slot& s = slots_[i];
        if (s.light < 0 || !s.built || static_cast<std::size_t>(s.light) >= lights.size()) continue;
        const auto& l = lights[static_cast<std::size_t>(s.light)];
        float strength = s.strength * range_fade(l.position, l.radius, camera);
        if (strength <= 0.0f) continue;
        lighting.point_shadow_light[n] = glm::vec4(l.position, l.radius);
        lighting.point_shadow_slot[n] = glm::vec4(static_cast<float>(cube_of(i) * kPointShadowFaces), strength,
                                                  keys_[static_cast<std::size_t>(s.light)], 0.0f);
        ++n;
    }
    for (std::uint32_t k = 0; k < dynamic_.size(); ++k) {
        const DynamicSlot& s = dynamic_[k];
        if (!s.used || s.strength <= 0.0f) continue;
        lighting.point_shadow_light[n] = glm::vec4(s.position, s.radius);
        lighting.point_shadow_slot[n] = glm::vec4(static_cast<float>(dynamic_cube(k) * kPointShadowFaces), s.strength,
                                                  0.0f, 0.0f);
        ++n;
    }
    lighting.point_shadow_params = glm::vec4(static_cast<float>(n), size ? 1.0f / static_cast<float>(size) : 0.0f,
                                             kPointShadowFaceScale, kPointShadowNear);
    tag_shadowed_lights(lighting);
}

} // namespace hailstone::render
