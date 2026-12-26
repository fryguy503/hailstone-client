#include "render/point_shadows.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>

#include "assets/model.h"
#include "assets/texture.h"
#include "core/frame_sections.h"
#include "render/culling.h"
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

bool point_shadow_in_view(const glm::mat4& view_proj, const glm::vec3& light, float radius) {
    const Frustum view = frustum_from(view_proj);
    // Reverse Z (FlyCamera::projection): plane 4 (z >= 0) is the far plane.
    constexpr std::size_t kFarPlane = 4;
    for (std::size_t i = 0; i < view.planes.size(); ++i) {
        if (i == kFarPlane) continue;
        const glm::vec3 normal(view.planes[i]);
        const float outside = -(glm::dot(normal, light) + view.planes[i].w);
        const float reach = (radius + kPointShadowViewPad) * glm::length(normal);
        if (std::isfinite(outside) && outside > reach) return false;
    }
    return true;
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

bool PointShadows::Slot::live_in_view(std::span<const assets::PointLight> lights,
                                     const std::optional<glm::mat4>& view_proj) const {
    if (!live) return false;
    const auto& lamp = lights[static_cast<std::size_t>(light)];
    return !view_proj || point_shadow_in_view(*view_proj, lamp.position, lamp.radius);
}

void PointShadows::mark_built(std::uint32_t slot, std::uint64_t texture_ms, std::span<const ShadowCutout> cutouts,
                              std::span<const PointShadowChunk> moving) {
    if (build_ && build_->slot == slot) build_.reset();
    auto& s = slots_[slot];
    s.built = true;
    s.texture_ms = texture_ms;
    s.cutouts.assign(cutouts.begin(), cutouts.end());
    s.moving.assign(moving.begin(), moving.end());
    s.build = ++builds_;
    s.occluder.clear(); // the cache it described is gone
    s.touched = PointShadowTouched{}; // the live cube is copied whole from the new cache
}

std::span<const float> PointShadows::occluder(std::uint32_t slot, std::uint64_t texture_ms) const {
    const Slot& s = slots_[slot];
    if (!s.built || refreshing(slot)) return {}; // a refresh has no occluder until read back anew
    for (const auto& cutout : s.cutouts)
        if (cutout.changed(s.texture_ms, texture_ms)) return {};
    return s.occluder;
}

std::optional<std::uint32_t> PointShadows::unread_slot() const {
    for (std::uint32_t i = 0; i < slot_count(); ++i)
        if (slots_[i].built && slots_[i].occluder.empty() && !(build_ && build_->slot == i)) return i;
    return std::nullopt;
}

void PointShadows::set_occluder(std::uint64_t build, std::vector<float> occluder) {
    for (Slot& s : slots_)
        if (s.built && s.build == build) {
            s.occluder = std::move(occluder);
            return;
        }
}

namespace {

// point_shadow_clip's near distance (shaders/lighting.glsl): nearer the light along a face, geometry is clipped.
constexpr float kPointShadowClipNear = 0.25f;
// Where a point on a face (ndc, -1..1) is sampled, 0..1: point_shadow_at's ndc * 0.5 + 0.5 (shaders/lighting.glsl).
float face_uv(float ndc) {
    return ndc * 0.5f + 0.5f;
}
// A face coordinate is clamped to a face's width beyond either edge before its cell is taken: a box near the light's
// plane can project far off the face, past what an int holds; the cells clamp it to the edge anyway.
constexpr float kFaceUvLowest = -1.0f;
constexpr float kFaceUvHighest = 2.0f;

// The cells of face `face`, cut into `cells` x `cells`, that a point in the box `lo`..`hi` (from the light) can be
// drawn on, padded by `pad` cells: the first and last column, then row. A box reaching the face's own plane (nearer
// than the clip) takes the whole face.
struct OccluderCells {
    int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
};
OccluderCells face_cells(std::uint32_t face, const glm::vec3& lo, const glm::vec3& hi, std::uint32_t cells, int pad) {
    const int last = static_cast<int>(cells) - 1;
    OccluderCells out{0, last, 0, last};
    const int axis = static_cast<int>(face / 2);
    const bool positive = face % 2 == 0;
    const float closest = positive ? lo[axis] : -hi[axis];
    const float farthest = positive ? hi[axis] : -lo[axis];
    if (!(closest > kPointShadowClipNear)) return out;
    // point_shadow_face: the x faces take y and z, the y faces x and z, the z faces x and y.
    const int u = axis == 0 ? 1 : 0, v = axis == 2 ? 1 : 2;
    // The column or row range of the transverse extent t0..t1 over the distance along the face (closest..farthest).
    auto range = [&](float t0, float t1, int& first_cell, int& last_cell) {
        const float least = std::min(t0 / closest, t0 / farthest), most = std::max(t1 / closest, t1 / farthest);
        auto cell = [cells](float ratio) {
            const float uv = std::clamp(face_uv(ratio * kPointShadowFaceScale), kFaceUvLowest, kFaceUvHighest);
            return static_cast<int>(std::floor(uv * static_cast<float>(cells)));
        };
        first_cell = std::clamp(cell(least) - pad, 0, last);
        last_cell = std::clamp(cell(most) + pad, 0, last);
    };
    range(lo[u], hi[u], out.x0, out.x1);
    range(lo[v], hi[v], out.y0, out.y1);
    return out;
}

OccluderCells occluder_cells(std::uint32_t face, const glm::vec3& lo, const glm::vec3& hi) {
    return face_cells(face, lo, hi, kPointShadowOccluderCells, kPointShadowOccluderCellPad);
}

} // namespace

void PointShadowRect::merge(const PointShadowRect& other) {
    if (other.empty()) return;
    if (empty()) {
        *this = other;
        return;
    }
    x0 = std::min(x0, other.x0);
    y0 = std::min(y0, other.y0);
    x1 = std::max(x1, other.x1);
    y1 = std::max(y1, other.y1);
}

PointShadowRect point_shadow_face_rect(std::uint32_t face, const glm::vec3& lo, const glm::vec3& hi,
                                       std::uint32_t size) {
    if (size == 0) return {};
    // A box with no number in it could be anywhere: the whole face.
    if (!std::isfinite(lo.x + lo.y + lo.z + hi.x + hi.y + hi.z)) return {0, 0, size, size};
    // The texels as cells of one texel each: the same projection the occluder's cells take.
    const OccluderCells cells = face_cells(face, lo, hi, size, kPointShadowTouchPad);
    return {static_cast<std::uint32_t>(cells.x0), static_cast<std::uint32_t>(cells.y0),
            static_cast<std::uint32_t>(cells.x1) + 1, static_cast<std::uint32_t>(cells.y1) + 1};
}

PointShadowTouched PointShadowTouched::none(std::uint32_t size) {
    PointShadowTouched out;
    out.size = size;
    out.whole = false;
    return out;
}

void PointShadowTouched::add(std::uint32_t face, const glm::vec3& lo, const glm::vec3& hi) {
    if (whole) return;
    if (face >= kPointShadowFaces) {
        whole = true; // not a face: what was touched is not known
        return;
    }
    faces[face].merge(point_shadow_face_rect(face, lo, hi, size));
}

std::vector<float> point_shadow_occluder(std::span<const std::byte> texels, std::uint32_t size, bool d16) {
    // On the frame's thread with either renderer, a cube a few frames after it is drawn: its own section, to see it.
    const core::frame_sections::Timed timed("light shadow occluder");
    const std::size_t texel_bytes = d16 ? sizeof(std::uint16_t) : sizeof(float);
    const std::size_t face_texels = std::size_t{size} * size;
    if (size == 0 || size % kPointShadowOccluderCells != 0 ||
        texels.size() < face_texels * kPointShadowFaces * texel_bytes)
        return {};
    constexpr float kUnorm16 = 65535.0f;
    const std::uint32_t per_cell = size / kPointShadowOccluderCells;
    std::vector<float> out(kPointShadowOccluderSize, 0.0f);
    if (d16) {
        // The farthest of each cell's 16-bit depths as they are (none is not a number), turned to [0, 1] once a cell:
        // the same floats as each texel's, since the turning keeps their order. A row is copied out whole and
        // compared as integers, which the compiler can do many at a time; a texel at a time this took milliseconds
        // for a cube of 512 texels a side.
        std::vector<std::uint16_t> cells(kPointShadowOccluderSize, 0);
        std::vector<std::uint16_t> row(size);
        for (std::size_t face = 0; face < kPointShadowFaces; ++face)
            for (std::uint32_t y = 0; y < size; ++y) {
                std::memcpy(row.data(), texels.data() + (face * face_texels + std::size_t{y} * size) * texel_bytes,
                            std::size_t{size} * texel_bytes);
                std::uint16_t* cell =
                    cells.data() + (face * kPointShadowOccluderCells + y / per_cell) * kPointShadowOccluderCells;
                const std::uint16_t* texel = row.data();
                for (std::uint32_t c = 0; c < kPointShadowOccluderCells; ++c, texel += per_cell) {
                    std::uint16_t farthest = cell[c];
                    for (std::uint32_t k = 0; k < per_cell; ++k) farthest = std::max(farthest, texel[k]);
                    cell[c] = farthest;
                }
            }
        for (std::size_t i = 0; i < cells.size(); ++i) out[i] = static_cast<float>(cells[i]) / kUnorm16;
        return out;
    }
    for (std::size_t face = 0; face < kPointShadowFaces; ++face) {
        for (std::uint32_t y = 0; y < size; ++y) {
            float* row = out.data() + (face * kPointShadowOccluderCells + y / per_cell) * kPointShadowOccluderCells;
            const std::byte* src = texels.data() + (face * face_texels + std::size_t{y} * size) * texel_bytes;
            for (std::uint32_t x = 0; x < size; ++x) {
                float depth = 0.0f;
                std::memcpy(&depth, src + std::size_t{x} * texel_bytes, sizeof(depth));
                // A texel that is not a number hides nothing.
                if (std::isnan(depth)) depth = std::numeric_limits<float>::infinity();
                float& cell = row[x / per_cell];
                cell = std::max(cell, depth);
            }
        }
    }
    return out;
}

bool point_shadow_hidden(std::span<const float> occluder, const glm::vec3& light, float light_radius,
                         const glm::vec3& center, float radius) {
    if (occluder.size() != kPointShadowOccluderSize || !(light_radius > 0.0f)) return false;
    const float padded = radius + kPointShadowOccluderPad;
    const glm::vec3 d = center - light;
    const float nearest = glm::length(d) - padded;
    if (!(nearest > 0.0f)) return false;
    // The caster's nearest depth (its distance over the light's radius, as the shaders write it), less the margin.
    const float depth = nearest / light_radius - kPointShadowOccluderDepthMargin;
    const glm::vec3 lo = d - padded, hi = d + padded;
    const std::uint32_t faces = point_shadow_faces(light, center, padded);
    for (std::uint32_t face = 0; face < kPointShadowFaces; ++face) {
        if (!(faces & (1u << face))) continue;
        const OccluderCells cells = occluder_cells(face, lo, hi);
        for (int y = cells.y0; y <= cells.y1; ++y)
            for (int x = cells.x0; x <= cells.x1; ++x) {
                const std::size_t i = (std::size_t{face} * kPointShadowOccluderCells + static_cast<std::size_t>(y)) *
                                          kPointShadowOccluderCells +
                                      static_cast<std::size_t>(x);
                if (!(occluder[i] < depth)) return false;
            }
    }
    return true;
}

std::optional<std::uint32_t> PointShadows::cutout_refresh(std::uint64_t texture_ms, std::size_t scheduled) {
    if (scheduled > 0 || build_) return std::nullopt; // one cube under way at a time; new lamps first
    for (std::uint32_t i = 0; i < slot_count(); ++i) {
        const auto slot = (refresh_from_ + i) % slot_count();
        const auto& s = slots_[slot];
        if (!s.built) continue;
        for (const auto& cutout : s.cutouts) {
            if (!cutout.changed(s.texture_ms, texture_ms)) continue;
            refresh_from_ = slot + 1;
            build_ = CubeBuild{slot, 0, 0, true, false};
            last_completed_.reset();
            slots_[slot].touched = PointShadowTouched{}; // the live cube copies the cache whole while it changes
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
    build_.reset();
    last_completed_.reset();
}

void PointShadows::reset() {
    refresh_from_ = 0;
    keys_.clear();
    for (Slot& s : slots_) s = Slot{};
    for (DynamicSlot& s : dynamic_) s = DynamicSlot{};
    build_.reset();
    last_completed_.reset();
}

void PointShadows::new_map(std::uint32_t generation) {
    if (map == generation) return;
    map = generation;
    reset();
}

void PointShadows::sync_frames(std::uint64_t abandoned_frames) {
    if (abandoned_frames == abandoned) {
        last_completed_.reset(); // its frame was submitted
        return;
    }
    abandoned = abandoned_frames;
    forget_touched();
    if (build_) {
        build_->next_face = 0;
        build_->texture_ms = 0;
        build_->started = false;
    }
    if (last_completed_) {
        const CompletedBuild done = *last_completed_;
        last_completed_.reset();
        build_ = CubeBuild{done.slot, 0, 0, done.refresh, false};
        if (!done.refresh) slots_[done.slot].built = false;
        slots_[done.slot].touched = PointShadowTouched{};
    }
}

void PointShadows::refresh_lamps(std::span<const assets::PointLight> lights, std::size_t first_changed) {
    keys_ = point_shadow_keys(lights);
    for (std::uint32_t i = 0; i < slots_.size(); ++i) {
        Slot& s = slots_[i];
        if (s.light >= 0 && static_cast<std::size_t>(s.light) >= first_changed) {
            s = Slot{};
            if (build_ && build_->slot == i) build_.reset();
            if (last_completed_ && last_completed_->slot == i) last_completed_.reset();
        }
    }
    if (build_) {
        // The work under way ends cleanly: its cube starts again at face 0.
        build_->next_face = 0;
        build_->texture_ms = 0;
        build_->started = false;
        if (build_->refresh) slots_[build_->slot].touched = PointShadowTouched{};
    }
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

float actor_shadow_near(const glm::vec3& light, const glm::vec3& center, float inside) {
    if (!(inside > 0.0f)) return kPointShadowNear;
    const float apart = glm::length(glm::vec2(center) - glm::vec2(light)) / inside;
    return glm::mix(kPointShadowNear, kActorShadowNear, glm::smoothstep(kActorShadowInside, kActorShadowBeside, apart));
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

LampShadowEntries::LampShadowEntries(std::span<const float> keys) {
    for (std::size_t i = 0; i < keys.size(); ++i)
        if (keys[i] > 0.0f) by_key_.emplace_back(keys[i], static_cast<std::uint32_t>(i));
    std::sort(by_key_.begin(), by_key_.end());
}

void LampShadowEntries::fill(const SceneLighting& lighting, std::span<std::int32_t> out,
                             std::vector<std::uint32_t>& written) const {
    for (std::uint32_t light : written)
        if (light < out.size()) out[light] = kNoLampShadow;
    written.clear();
    // The first entry holding a light's key is its entry; the count rounded as the shaders round it.
    const int count = std::clamp(static_cast<int>(lighting.point_shadow_params.x + 0.5f), 0,
                                 static_cast<int>(kMaxPointShadows));
    // `out` is write-only (mapped GPU memory): an entry whose key an earlier one holds is skipped instead.
    std::array<float, kMaxPointShadows> seen{};
    for (int entry = 0; entry < count; ++entry) {
        const float key = lighting.point_shadow_slot[static_cast<std::size_t>(entry)].z;
        if (!(key > 0.0f)) continue; // a moving light's entry, or none
        if (std::find(seen.begin(), seen.begin() + entry, key) != seen.begin() + entry) continue;
        seen[static_cast<std::size_t>(entry)] = key;
        const auto first = std::lower_bound(by_key_.begin(), by_key_.end(), std::pair(key, std::uint32_t{0}));
        for (auto it = first; it != by_key_.end() && it->first == key; ++it) {
            if (it->second >= out.size()) continue;
            out[it->second] = entry;
            written.push_back(it->second);
        }
    }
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
        build_.reset();
        last_completed_.reset();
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
    for (std::uint32_t i = 0; i < slots_.size(); ++i) {
        Slot& s = slots_[i];
        if (s.light >= 0 && std::none_of(candidates.begin(), candidates.end(),
                                         [&](const Candidate& c) { return c.light == s.light; })) {
            s = Slot{};
            if (build_ && build_->slot == i) build_.reset();
            if (last_completed_ && last_completed_->slot == i) last_completed_.reset();
        }
    }
    for (const Candidate& c : candidates) {
        if (std::any_of(slots_.begin(), slots_.end(), [&](const Slot& s) { return s.light == c.light; })) continue;
        for (std::uint32_t i = 0; i < slots_.size(); ++i)
            if (slots_[i].light < 0) {
                slots_[i] = Slot{};
                slots_[i].light = c.light;
                if (build_ && build_->slot == i) build_.reset();
                if (last_completed_ && last_completed_->slot == i) last_completed_.reset();
                break;
            }
    }
    // One cube under way at a time: start the nearest unbuilt slot when none is.
    if (!build_) {
        std::vector<std::uint32_t> unbuilt;
        for (std::uint32_t i = 0; i < slots_.size(); ++i)
            if (slots_[i].light >= 0 && !slots_[i].built) unbuilt.push_back(i);
        std::sort(unbuilt.begin(), unbuilt.end(), [&](std::uint32_t a, std::uint32_t b) {
            return glm::length(lights[static_cast<std::size_t>(slots_[a].light)].position - camera) <
                   glm::length(lights[static_cast<std::size_t>(slots_[b].light)].position - camera);
        });
        if (!unbuilt.empty()) {
            build_ = CubeBuild{unbuilt.front(), 0, 0, false, false};
            last_completed_.reset();
        }
    }
    if (build_) builds.push_back(build_->slot);
    // A built shadow fades in over a quarter second, so a cube arriving does not pop.
    for (Slot& s : slots_)
        s.strength = s.built ? std::min(s.strength + dt * 4.0f, 1.0f) : 0.0f;
    return builds;
}

std::optional<PointShadows::CubeFaces> PointShadows::next_cube_faces(std::uint64_t texture_ms) {
    if (!build_ || build_->next_face >= kPointShadowFaces) return std::nullopt;
    if (!build_->started) {
        build_->texture_ms = texture_ms;
        build_->started = true;
    }
    const std::uint32_t per_frame = all_faces_ ? kPointShadowFaces : kPointShadowFacesPerFrame;
    const std::uint32_t count = std::min(per_frame, kPointShadowFaces - build_->next_face);
    // A frame that redraws a cache face must copy the live cube whole: it still holds the old cache.
    slots_[build_->slot].touched = PointShadowTouched{};
    return CubeFaces{build_->slot, build_->next_face, count, build_->refresh};
}

void PointShadows::finish_cube_faces(std::uint32_t faces, std::span<const ShadowCutout> cutouts,
                                     std::span<const PointShadowChunk> moving) {
    if (!build_ || faces == 0) return;
    const std::uint32_t remaining = kPointShadowFaces - build_->next_face;
    build_->next_face += std::min(faces, remaining);
    if (build_->next_face < kPointShadowFaces) return;
    const CubeBuild done = *build_;
    build_.reset();
    mark_built(done.slot, done.texture_ms, cutouts, moving);
    last_completed_ = CompletedBuild{done.slot, done.refresh};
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
