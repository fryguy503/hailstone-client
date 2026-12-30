#include "render/zone_draw_plan.h"

#include <algorithm>
#include <cmath>

#include "render/material_state.h"
#include "render/zone_light_pass.h"
#include "render/zone_surface.h"

namespace hailstone::render {

using namespace zone_flags;

std::uint32_t zone_draw_flags(const ZoneDraw& d, bool unlit_view, std::uint32_t copies) {
    return (unlit_view || !d.lit ? kUnlit : 0u) | (d.fog ? 0u : kNoFog) | (d.multipass && !unlit_view ? kMultiPass : 0u) |
           (d.liquid == ZoneLiquid::Water ? kWaterSurface | copies : 0u) |
           (d.liquid == ZoneLiquid::Lava ? kLavaSurface : 0u) | (d.land_splat ? kLandSplat : 0u) |
           zone_surface::view_surface_flags(d.surface, unlit_view);
}

ZonePush zone_push(const ZoneDraw& d, std::uint32_t flags, std::uint64_t time_ms, float lod_scale, bool relief) {
    ZonePush pc{};
    pc.tex = {animated_texture_slot(d.frame_slots, 0, time_ms, d.frame_delay_ms), d.extra_slots[0], d.extra_slots[1],
              d.extra_slots[2]};
    // The heightmap tiles bind their third detail map in slot 4.
    if (!relief) flags &= ~zone_surface::kClassicRelief;
    pc.tex2 = {d.extra_slots[3], d.mode, flags, d.maps};
    pc.params = glm::vec4(d.alpha_ref, d.opacity, d.param_z, static_cast<float>(relief ? d.height_slot : 0u));
    pc.slide = d.slide;
    pc.extra = d.extra;
    pc.extra2 = d.extra2;
    pc.extra3 = d.extra3;
    // A level of detail fades into its neighbours (render/lod_bands.h): its band as the scene sees it. Only the
    // classic effect is banded (a replacement model's), which leaves extra3 to it.
    if (d.lod.banded()) {
        pc.tex2.z |= kLodFading;
        pc.extra3 = glm::vec4(d.lod.near * lod_scale, d.lod.far * lod_scale, kLodFade, 0.0f);
    }
    pc.extra4 = d.extra4;
    return pc;
}

void zone_phase_order(std::span<const ZoneDraw> draws, std::span<const ZoneDraw* const> water, ZonePhase phase,
                      bool modern, bool hide_flames, std::vector<const ZoneDraw*>& out) {
    out.clear();
    out.reserve(draws.size());
    if (phase == ZonePhase::Translucent && modern) out.insert(out.end(), water.begin(), water.end());
    for (const auto& d : draws) {
        if (d.flame && hide_flames) continue;
        if (phase == ZonePhase::Opaque && zone_late(d, modern)) continue;
        if (phase == ZonePhase::Translucent && (!zone_late(d, modern) || zone_modern_water(d, modern))) continue;
        if (phase == ZonePhase::ClassicSolid && d.pass != ZonePass::Opaque) continue;
        if (phase == ZonePhase::ClassicRest && d.pass == ZonePass::Opaque) continue;
        out.push_back(&d);
    }
}

std::vector<glm::vec3> zone_instance_origins(std::span<const ZoneGpuInstance> instances) {
    std::vector<glm::vec3> out;
    out.reserve(instances.size());
    for (const auto& i : instances) out.emplace_back(i.row[0].w, i.row[1].w, i.row[2].w);
    return out;
}

void zone_alpha_chunks(const ZoneDraw& d, std::span<const ZoneChunk> chunks, const Frustum& frustum,
                       const glm::mat4& view_proj, bool reversed_depth, const ZoneLod& lod,
                       std::vector<ZoneAlphaChunk>& out) {
    if (!box_in_frustum(frustum, Box{d.box_min, d.box_max})) return;
    for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i) {
        const auto& c = chunks[i];
        if (!box_in_frustum(frustum, Box{c.box_min, c.box_max}) || !lod.shows(d, c, kSceneLod)) continue;
        const auto clip = view_proj * glm::vec4((c.box_min + c.box_max) * 0.5f, 1.0f);
        // Reversed depth is 0 far and 1 near; conventional the other way round, so it is turned over.
        const float z = clip.w > 0.0f ? clip.z / clip.w : (reversed_depth ? 1.0f : 0.0f);
        const float depth = std::isfinite(z) ? (reversed_depth ? z : 1.0f - z) : 1.0f;
        out.push_back({i, depth});
    }
}

void zone_sort_alpha_chunks(std::vector<ZoneAlphaChunk>& chunks) {
    std::sort(chunks.begin(), chunks.end(), [](const ZoneAlphaChunk& a, const ZoneAlphaChunk& b) {
        return a.depth != b.depth ? a.depth < b.depth : a.index < b.index;
    });
}

ZonePush zone_shadow_push(const ZoneDraw* d, std::uint32_t layer, std::uint64_t texture_ms) {
    ZonePush pc{};
    pc.tex2.w = layer;
    if (d) {
        pc.tex.x = animated_texture_slot(d->frame_slots, 0, texture_ms, d->frame_delay_ms);
        pc.params = glm::vec4(d->alpha_ref, 1.0f, 0.0f, 0.0f);
    }
    return pc;
}

void zone_point_reach(const ZoneDraw& solid, std::span<const ZoneDraw> draws, std::span<const ZoneChunk> chunks,
                      const glm::vec3& light, float radius, ZonePointReach& out, bool cached) {
    out.chunks.clear();
    out.moving.clear();
    out.cutouts.clear();
    auto in_reach = [&](const glm::vec3& lo, const glm::vec3& hi) {
        glm::vec3 nearest = glm::clamp(light, lo, hi);
        return glm::dot(nearest - light, nearest - light) <= radius * radius;
    };
    auto add = [&](const ZoneDraw& d) {
        if (d.chunk_count == 0 || !in_reach(d.box_min, d.box_max)) return;
        // Point shadows use an exact LOD independent of the eye. A fixed lamp can retain its moving
        // chunks' face masks because the bounds include their whole animation.
        if (!lod_shows(d.lod, 0.0f, kPointShadowLod)) return;
        auto& list = cached && d.moving ? out.moving : out.chunks;
        bool track = cached && !d.moving && d.animated_cutout;
        for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i) {
            const auto& c = chunks[i];
            if (!in_reach(c.box_min, c.box_max)) continue;
            list.push_back({i, point_shadow_faces(light, c.box_min, c.box_max)});
            if (track) {
                out.cutouts.push_back({d.frame_delay_ms, d.frame_slots.size()});
                track = false;
            }
        }
    };
    add(solid);
    for (const ZoneDraw& d : draws)
        if (zone_casts_shadow(d) && !zone_casts_untextured(d)) add(d);
}

ZonePush zone_point_shadow_push(const ZoneDraw* d, std::uint32_t face, const glm::vec3& light, float radius,
                                std::uint64_t texture_ms, std::uint32_t layer) {
    ZonePush pc{};
    pc.tex2.w = face;
    pc.tex2.z = layer;
    pc.slide = glm::vec4(light, radius);
    pc.extra = glm::vec4(kPointShadowFaceScale, kPointShadowNear, 0.0f, 0.0f);
    pc.params = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
    if (d) {
        pc.tex.x = animated_texture_slot(d->frame_slots, 0, texture_ms, d->frame_delay_ms);
        pc.params.x = d->alpha_ref;
    }
    return pc;
}

float zone_light_in_view(const glm::mat4& view_proj, std::span<const assets::PointLight> lamps,
                         const SceneLighting& lighting) {
    const Frustum frustum = frustum_from(view_proj);
    const auto share = [&](const glm::vec3& at, float radius) {
        const bool reaches = radius > 0.0f && box_in_frustum(frustum, sphere_box(at, radius));
        return reaches ? sphere_screen_share(view_proj, at, radius) : 0.0f;
    };
    float lamp_share = 0.0f;
    for (const assets::PointLight& lamp : lamps) lamp_share += share(lamp.position, lamp.radius);
    // The dynamic lights the shaders loop over (SceneLighting::params.z).
    const auto dynamic = std::min(static_cast<std::size_t>(std::max(lighting.params.z, 0.0f) + 0.5f),
                                  lighting.lights.size());
    float dynamic_share = 0.0f;
    for (std::size_t i = 0; i < dynamic; ++i) {
        const glm::vec4& light = lighting.lights[i].position_radius;
        dynamic_share += share(glm::vec3(light), light.w);
    }
    return zone_light_work(lamp_share, dynamic_share);
}

bool zone_mirror_height(std::span<const ZoneDraw* const> water, std::span<const ZoneChunk> chunks,
                        const glm::mat4& view_proj, const glm::vec3& eye, bool show_distant, float& height) {
    const auto visible = frustum_from(view_proj);
    float best = 0.0f;
    for (const auto* d : water) {
        if (d->distant && !show_distant) continue;
        for (unsigned i = d->first_chunk; i < d->first_chunk + d->chunk_count; ++i) {
            const auto& c = chunks[i];
            const auto size = c.box_max - c.box_min;
            if (size.z > 0.3f || c.box_max.z > eye.z || !box_in_frustum(visible, {c.box_min, c.box_max})) continue;
            const glm::vec3 delta = eye - glm::clamp(eye, c.box_min, c.box_max);
            const float weight = size.x * size.y / (glm::dot(delta, delta) + 1.0f);
            if (weight > best) {
                best = weight;
                height = (c.box_min.z + c.box_max.z) * 0.5f;
            }
        }
    }
    return best > 0.0f;
}

void zone_motion_rows(std::span<const ZoneMotion> motions, std::span<const assets::ObjectAnimation> animations,
                      std::uint64_t ms, bool continuous, std::vector<std::vector<glm::mat4>>& poses,
                      std::vector<ZoneMotionRow>& previous, std::span<ZoneMotionRow> out) {
    continuous = continuous && previous.size() == motions.size();
    poses.resize(animations.size());
    for (std::size_t a = 0; a < animations.size(); ++a) animations[a].pose(ms, poses[a]);
    previous.resize(motions.size());
    if (out.size() >= 2) out[0] = out[1] = kZoneMotionIdentity;
    for (std::size_t k = 0; k < motions.size() && (k + 1) * 2 + 1 < out.size(); ++k) {
        const std::vector<glm::mat4>& pose = poses[motions[k].animation];
        const glm::mat4 m = motions[k].node < pose.size() ? pose[motions[k].node] : glm::mat4(1.0f);
        ZoneMotionRow rows;
        for (int r = 0; r < 3; ++r) rows[static_cast<std::size_t>(r)] = glm::vec4(m[0][r], m[1][r], m[2][r], m[3][r]);
        out[(k + 1) * 2] = rows;
        out[(k + 1) * 2 + 1] = continuous ? previous[k] : rows;
        previous[k] = rows;
    }
}


ZoneMovingCasters zone_moving_casters(const ZoneDraw& solid, std::span<const ZoneDraw> draws,
                                      std::span<const ZoneChunk> chunks) {
    ZoneMovingCasters out;
    const auto add = [&](const ZoneDraw& d) {
        for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count && i < chunks.size(); ++i) {
            const ZoneChunk& chunk = chunks[i];
            if (d.moving) out.moving.push_back({chunk.box_min, chunk.box_max});
            else if (chunk.sways) out.swaying.push_back({chunk.box_min, chunk.box_max});
        }
    };
    add(solid);
    for (const ZoneDraw& d : draws)
        if (zone_casts_shadow(d) && !zone_casts_untextured(d)) add(d);
    return out;
}

bool ZoneMovingCasters::in(const Frustum& view, const glm::vec4& wind) const {
    const auto seen = [&](const Box& box) { return box_in_frustum(view, box); };
    return std::any_of(moving.begin(), moving.end(), seen) ||
           (wind.z > 0.0f && std::any_of(swaying.begin(), swaying.end(), seen));
}

ShadowMotion ZoneMovingCasters::motion(const Frustum& view, const glm::vec4& wind) const {
    const auto seen = [&](const Box& box) { return box_in_frustum(view, box); };
    if (std::any_of(moving.begin(), moving.end(), seen)) return ShadowMotion::Busy;
    return in(view, wind) ? ShadowMotion::Sway : ShadowMotion::None;
}

} // namespace hailstone::render
