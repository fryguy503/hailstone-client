#include "render/object_plan.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "game/view_distance.h"
#include "render/cover_map.h"
#include "render/material_state.h"

namespace hailstone::render {

void ObjectMotion::begin(std::uint64_t frame) {
    if (frame_ == frame) return;
    frame_ = frame;
    std::swap(now_, before_);
    now_.clear();
}

glm::mat4 ObjectMotion::before(std::uint64_t key, const glm::mat4& transform) {
    if (!key) return transform;
    glm::mat4 out = transform;
    if (auto it = before_.find(key); it != before_.end()) out = it->second;
    now_[key] = transform;
    return out;
}

void ObjectMotion::clear() {
    now_.clear();
    before_.clear();
    frame_ = 0;
}

void plan_object_instances(std::span<const ObjectInstance> instances,
                           const std::function<const ObjectModel*(int)>& model_for, const glm::mat4* view_proj,
                           std::uint32_t max_instances, ObjectMotion* motion, std::span<glm::mat4> now,
                           std::span<glm::mat4> before, ObjectFramePlan& out) {
    out.clear();
    // Only pay for the extra bounds pass under pressure. Count by priority first, then spend each class's share in
    // input order so opaque and additive draws keep their order across the limit.
    enum Rank : std::uint8_t { Interactive, InView, Caster, Other, Unloaded };
    std::array<std::size_t, Unloaded> keep{};
    const std::size_t limit = std::min<std::size_t>(max_instances, now.size());
    const bool crowded = instances.size() > limit;
    if (crowded) {
        const auto frustum = view_proj ? frustum_from(*view_proj) : Frustum{};
        for (const ObjectInstance& instance : instances) {
            Rank rank = Unloaded;
            if (const auto* g = model_for(instance.model)) {
                const auto bounds = transform_sphere(instance.transform, g->bounds);
                const bool preview = instance.placement_preview != ObjectPlacementPreview::None;
                if (!view_proj || box_in_frustum(frustum, sphere_box(bounds.center, bounds.radius)))
                    rank = preview || instance.transient ? Interactive : InView;
                else
                    rank = g->casts && !preview ? Caster : Other;
                ++keep[rank];
            }
            out.ranks.push_back(rank);
        }
        std::size_t left = limit;
        for (std::size_t rank = 0; rank < keep.size(); ++rank) {
            const auto take = std::min(left, keep[rank]);
            out.stats.dropped += keep[rank] - take;
            if (rank <= InView) out.stats.dropped_visible += keep[rank] - take;
            left -= take;
            keep[rank] = take;
        }
    }
    for (std::size_t i = 0; i < instances.size(); ++i) {
        if (crowded) {
            const auto rank = out.ranks[i];
            if (rank == Unloaded) continue;
            if (keep[rank] == 0) {
                out.ranks[i] = ObjectFramePlan::kDropped;
                continue;
            }
            --keep[rank];
        }
        const auto& instance = instances[i];
        const auto* model = model_for(instance.model);
        if (!model) continue;
        const auto slot = static_cast<std::uint32_t>(out.prepared.size());
        if (slot >= limit) break; // only where the limit's count was wrong; never in practice
        now[slot] = instance.transform;
        if (motion && slot < before.size()) before[slot] = motion->before(instance.motion_key, instance.transform);
        out.prepared.push_back({model, slot, transform_sphere(instance.transform, model->bounds), instance.transform,
                                instance.placement_preview, instance.motion_key});
    }
    out.stats.prepared = out.prepared.size();
}

void plan_object_visible(std::span<const ObjectPrepared> prepared, const glm::mat4& view_proj, ObjectPhase phase,
                         bool reversed_depth, std::vector<ObjectVisible>& visible, std::vector<ObjectVisible>& blended) {
    visible.clear();
    blended.clear();
    const Frustum frustum = frustum_from(view_proj);
    // Reversed Z: the smaller projected depth is farther away; conventional, the larger. A sphere overlapping the eye
    // can have its centre behind it, in which case draw it at the near end.
    const float near_end = reversed_depth ? 1.0f : 0.0f;
    for (const auto& p : prepared) {
        if (!box_in_frustum(frustum, sphere_box(p.bounds.center, p.bounds.radius))) continue;
        visible.push_back({&p, 0.0f});
        if (phase != ObjectPhase::Opaque && p.model->blends) {
            const glm::vec4 clip = view_proj * glm::vec4(p.bounds.center, 1.0f);
            const float depth = clip.w > 0.0f ? clip.z / clip.w : near_end;
            blended.push_back({&p, std::isfinite(depth) ? depth : near_end});
        }
    }
    // Stable identities settle equal depths even when a container changes iteration order.
    std::sort(blended.begin(), blended.end(), [reversed_depth](const ObjectVisible& a, const ObjectVisible& b) {
        if (a.depth != b.depth) return reversed_depth ? a.depth < b.depth : a.depth > b.depth;
        if (a.prepared->motion_key != b.prepared->motion_key) return a.prepared->motion_key < b.prepared->motion_key;
        return a.prepared->instance < b.prepared->instance;
    });
}

ObjectPush object_scene_push(const glm::mat4& view_proj, const glm::vec3& camera_pos, const game::ViewDistance& view,
                             float brightness) {
    ObjectPush pc{};
    pc.view_proj = view_proj;
    pc.fog_color = glm::vec4(view.fog_color, view.fog_density); // a: the exp2 fog's density
    pc.camera_pos = glm::vec4(camera_pos, brightness);
    return pc;
}

void object_part_push(ObjectPush& pc, const ObjectPart& part, const ObjectPrepared& p, const game::ViewDistance& view,
                      bool modern, float brightness, std::uint64_t time_ms) {
    pc.texture = object_frame_texture(part, time_ms) | (part.surface.normal << 16);
    pc.camera_pos.w = modern ? part.surface.shine : brightness;
    pc.instance = p.instance;
    pc.maps = part.maps;
    pc.flags = part.surface.flags | (part.lit ? 0u : object_flags::kUnlit) | (part.fog ? 0u : object_flags::kNoFog) |
               (static_cast<std::uint32_t>(p.placement_preview) << object_flags::kPreviewShift);
    pc.fog = part.fog ? glm::vec4(view.fog_start, view.fog_end, part.alpha_ref, part.opacity)
                      : glm::vec4(kNoFogStart, kNoFogEnd, part.alpha_ref, part.opacity);
}

ObjectPush object_layer_push(const SceneLighting& lighting, std::uint32_t layer, const glm::mat4* mirror, float height) {
    ObjectPush pc{};
    if (mirror) {
        pc.view_proj = *mirror;
        pc.fog_color = glm::vec4(glm::vec3(lighting.sky + lighting.light * 0.4f), height);
    } else {
        pc.view_proj = layer == kCoverLayer ? cover_view_proj(lighting.cover, lighting.cover_params)
                                            : lighting.shadow_view_proj[layer];
    }
    pc.fog = glm::vec4(kNoFogStart, kNoFogEnd, 0.0f, 1.0f);
    return pc;
}

void plan_object_layer_casters(std::span<const ObjectPrepared> prepared, const SceneLighting& lighting,
                               std::uint32_t layer, const ObjectPush& pc, std::vector<const ObjectPrepared*>& out) {
    out.clear();
    if (!object_layer_drawn(layer)) return;
    // Only the casters that can reach the layer, as the zone's chunks (ZoneRenderer::draw_shadow): the layer's clip
    // volume, or the cover map's box.
    const bool cover = layer == kCoverLayer;
    const Frustum frustum = cover ? Frustum{} : frustum_from(pc.view_proj);
    const Box area = cover ? cover_box(lighting.cover, lighting.cover_params) : Box{};
    for (const ObjectPrepared& p : prepared) {
        if (!p.casts(cover)) continue;
        const Box b = sphere_box(p.bounds.center, p.bounds.radius);
        if (cover ? !boxes_overlap(b, area) : !box_in_frustum(frustum, b)) continue;
        out.push_back(&p);
    }
}

std::uint64_t object_placement_hash(std::uint64_t seed, const glm::mat4& transform) {
    std::uint64_t h = seed;
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &transform[c][r], sizeof(bits));
            h = (h ^ bits) * 1099511628211ull;
        }
    h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ull;
    h = (h ^ (h >> 27)) * 0x94d049bb133111ebull;
    return h ^ (h >> 31);
}

std::uint64_t object_cover_signature(std::span<const ObjectPrepared> prepared, const SceneLighting& lighting) {
    const Box area = cover_box(lighting.cover, lighting.cover_params);
    std::uint64_t signature = 0;
    for (const ObjectPrepared& p : prepared) {
        if (!p.casts(true) || !boxes_overlap(sphere_box(p.bounds.center, p.bounds.radius), area)) continue;
        signature += object_placement_hash(p.model->cover_id, p.transform);
    }
    return signature;
}


std::uint64_t object_shadow_hash(const ObjectModel& model, const glm::mat4& transform, std::uint64_t time_ms) {
    std::uint64_t h = reinterpret_cast<std::uintptr_t>(&model);
    for (const auto& part : model.parts)
        if (part.casts(false) && part.alpha_ref > 0.0f) h = (h ^ object_frame_texture(part, time_ms)) * 1099511628211ull;
    return object_placement_hash(h, transform);
}

std::uint64_t object_shadow_signature(std::span<const ObjectPrepared> prepared, const Frustum& view,
                                      std::uint64_t time_ms) {
    std::uint64_t signature = 0;
    for (const ObjectPrepared& p : prepared)
        if (p.casts() && box_in_frustum(view, sphere_box(p.bounds.center, p.bounds.radius)))
            signature += object_shadow_hash(*p.model, p.transform, time_ms);
    return signature;
}

} // namespace hailstone::render
