#include "render/lamp_shadow_plan.h"

#include <algorithm>
#include <utility>

#include "assets/model.h"
#include "render/scene_lighting.h"

namespace hailstone::render {

std::uint32_t lamp_map_number(std::uint32_t size, std::uint64_t epoch) {
    // PointShadows::map starts at 0, as a map never made: the number of a map that is made is never 0.
    const auto number = static_cast<std::uint32_t>((epoch * 2654435761u) ^ (std::uint64_t{size} << 20));
    return number ? number : 1u;
}

void LampShadowPlan::plan(PointShadows& shadows, std::uint32_t slots, std::uint32_t size, std::uint64_t epoch,
                          std::span<const assets::PointLight> lights, const glm::vec3& camera, float dt,
                          const Daylight& sky, std::uint64_t texture_ms, SceneLighting& lighting,
                          const Movers& movers, const DynamicShadowLights& moving_lights,
                          const glm::mat4* view_proj) {
    cubes_.clear();
    live_.clear();
    copies_.clear();
    read_ask_.reset();
    slots = std::min(slots, kMaxPointShadows);
    size_ = slots && !lights.empty() ? size : 0u;
    map_cubes_ = size_ ? point_shadow_cubes(slots) : 0u;
    if (!keyed_ || keyed_lights_ != lights.size()) {
        by_key_ = LampShadowEntries(point_shadow_keys(lights));
        entries_.assign(lights.size(), kNoLampShadow);
        shadowed_.clear();
        keyed_lights_ = lights.size();
        keyed_ = true;
    }
    if (!size_) {
        for (const std::uint32_t light : shadowed_) entries_[light] = kNoLampShadow;
        shadowed_.clear();
        return;
    }
    shadows.sync(slots, lamp_map_number(size_, epoch));
    shadows.set_dynamic(moving_lights, camera);
    // As plan_point_shadows and draw_point_shadows: a new light's cube, else one whose cutouts changed, one cube under
    // way at a time, its faces a couple a frame (next_cube_faces).
    const std::vector<std::uint32_t> builds = shadows.update(lights, camera, dt, sky);
    shadows.cutout_refresh(texture_ms, builds.size());
    if (const auto faces = shadows.next_cube_faces(texture_ms)) {
        const auto& s = shadows.slots()[faces->slot];
        if (s.light >= 0 && static_cast<std::size_t>(s.light) < lights.size()) {
            const auto& l = lights[static_cast<std::size_t>(s.light)];
            cubes_.push_back({faces->slot, l.position, l.radius, faces->first_face, faces->count, faces->refresh});
        }
    }
    // As apply_point_shadows: a cache with movers in its light's reach (or the zone's animated chunks) goes live.
    for (std::uint32_t i = 0; i < shadows.slot_count(); ++i) {
        const auto& s = shadows.slots()[i];
        const bool lit = s.light >= 0 && static_cast<std::size_t>(s.light) < lights.size();
        // The cache as it is now: none while a cutout in reach waits to be drawn again.
        const auto occluder = shadows.occluder(i, texture_ms);
        bool movers_in_reach = false;
        if (s.built && movers && lit) {
            const auto& l = lights[static_cast<std::size_t>(s.light)];
            movers_in_reach = movers(l.position, l.radius, occluder);
        }
        shadows.set_live(i, movers_in_reach);
        if (!s.live || !lit) continue;
        const auto& l = lights[static_cast<std::size_t>(s.light)];
        LampLive live{i, shadows.cube_of(i), l.position, l.radius, s.moving};
        live.occluder = occluder;
        live_.push_back(std::move(live));
        copies_.push_back({i, shadows.cube_of(i)});
    }
    // As draw_point_shadows: a moving light's whole cube while its sphere touches the view; out of view it keeps old
    // depths until a pixel can read it again.
    for (std::uint32_t k = 0; k < shadows.dynamic_slots().size(); ++k) {
        const auto& d = shadows.dynamic_slots()[k];
        if (!d.used || (view_proj && !point_shadow_in_view(*view_proj, d.position, d.radius))) continue;
        LampLive cube{k, shadows.dynamic_cube(k), d.position, d.radius};
        cube.moving_light = true;
        cube.skip_spawn = d.skip_spawn;
        cube.skip_around = d.skip_around;
        live_.push_back(std::move(cube));
    }
    shadows.apply(lighting, lights, camera, size_);
    by_key_.fill(lighting, entries_, shadowed_);
    // A drawn cache not read yet, as draw_point_shadows asks; a whole number of occluder cells a face, or the read
    // would make none and be asked for again each frame.
    if (size_ % kPointShadowOccluderCells == 0)
        if (const auto slot = shadows.unread_slot()) read_ask_ = ReadAsk{*slot, shadows.slots()[*slot].build};
}

void LampShadowPlan::read_back(PointShadows& shadows, std::uint64_t tag, std::uint32_t size,
                               std::span<const std::uint16_t> texels) {
    shadows.set_occluder(tag, point_shadow_occluder(std::as_bytes(texels), size, true));
}

void LampShadowPlan::built(PointShadows& shadows, std::span<const std::vector<ShadowCutout>> cutouts,
                           std::span<const std::vector<PointShadowChunk>> moving) {
    // The cube's start gave its clock (next_cube_faces); this frame's reach its cutouts and moving chunks, as
    // draw_point_shadows takes the last frame's.
    for (std::size_t i = 0; i < cubes_.size(); ++i)
        shadows.finish_cube_faces(
            cubes_[i].face_count,
            i < cutouts.size() ? std::span<const ShadowCutout>(cutouts[i]) : std::span<const ShadowCutout>{},
            i < moving.size() ? std::span<const PointShadowChunk>(moving[i]) : std::span<const PointShadowChunk>{});
    cubes_.clear();
}

} // namespace hailstone::render
