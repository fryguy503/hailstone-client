#include "render/point_shadow_pass.h"

#include <algorithm>
#include <limits>

#include "assets/model.h"
#include "core/log.h"
#include "render/actor_renderer.h"
#include "render/object_renderer.h"
#include "render/scene_lighting.h"
#include "render/zone_renderer.h"

namespace hailstone::render {

void sync_point_shadows(PointShadows& shadows, const VkContext& vk) {
    shadows.sync(vk.point_shadow_slots(), vk.point_shadow_generation());
    shadows.sync_frames(vk.abandoned_frames());
}

std::vector<std::uint32_t> plan_point_shadows(PointShadows& shadows, const VkContext& vk,
                                              std::span<const assets::PointLight> lights, const glm::vec3& camera,
                                              float dt, const ActorRenderer* actors, SceneLighting& lighting,
                                              const ObjectRenderer* objects) {
    sync_point_shadows(shadows, vk);
    std::vector<std::uint32_t> builds = shadows.update(lights, camera, dt);
    apply_point_shadows(shadows, vk, lights, camera, actors, lighting, objects);
    return builds;
}

void apply_point_shadows(PointShadows& shadows, const VkContext& vk, std::span<const assets::PointLight> lights,
                         const glm::vec3& camera, const ActorRenderer* actors, SceneLighting& lighting,
                         const ObjectRenderer* objects, std::optional<std::uint64_t> texture_ms) {
    for (std::uint32_t i = 0; i < shadows.slot_count(); ++i) {
        const PointShadows::Slot& s = shadows.slots()[i];
        bool live = false;
        if (s.built && (actors || objects)) {
            const auto& l = lights[static_cast<std::size_t>(s.light)];
            const auto occluder = texture_ms ? shadows.occluder(i, *texture_ms) : std::span<const float>{};
            live = (actors && actors->any_in_reach(l.position, l.radius, occluder)) ||
                   (objects && objects->any_in_reach(l.position, l.radius));
        }
        shadows.set_live(i, live);
    }
    shadows.apply(lighting, lights, camera, vk.point_shadow_size());
}

void draw_point_shadows(VkContext& vk, const FrameInfo& frame, PointShadows& shadows,
                        std::span<const assets::PointLight> lights, std::span<const std::uint32_t> builds,
                        ZoneRenderer& zone, ActorRenderer* actors, ObjectRenderer* objects,
                        const std::optional<glm::mat4>& view_proj) {
    // The cache read back in an earlier frame, now done: its slot's occluder, unless that cache was redrawn since.
    if (auto read = vk.take_point_shadow_read())
        shadows.set_occluder(read->tag, point_shadow_occluder(read->texels, vk.point_shadow_size(),
                                                              vk.shadow_format() == VK_FORMAT_D16_UNORM));
    // A frame recorded but never run left the live cubes as they were before it: what it touched says nothing, and a
    // cube it was drawing starts again at face 0.
    shadows.sync_frames(vk.abandoned_frames());
    bool drawn = false; // a cube changed or was read back this frame
    ZoneRenderer::PointReach reach; // a light's chunks in reach, found once for the faces drawn this frame
    // A refresh starts here, after the new lamps (builds): one cube under way at a time.
    shadows.cutout_refresh(zone.shadow_texture_ms(), builds.size());
    if (const auto faces = shadows.next_cube_faces(zone.shadow_texture_ms())) {
        const auto& s = shadows.slots()[faces->slot];
        const auto& l = lights[static_cast<std::size_t>(s.light)];
        // The reach of this frame: the cube's faces may come from three of them, and the last gives its cutouts.
        zone.point_reach(l.position, l.radius, reach, true);
        if (faces->first_face == 0 && !s.built)
            log::debug("light shadow {}: light {} at ({:.0f}, {:.0f}, {:.0f}), reach {:.0f}", faces->slot,
                       s.light, l.position.x, l.position.y, l.position.z, l.radius);
        const DebugLabel label(frame.cmd, faces->refresh ? "light cube (cached, refreshed)" : "light cube (cached)");
        const bool layered =
            vk.begin_point_shadow_layers(frame, faces->slot * kPointShadowFaces + faces->first_face, faces->count, true);
        for (std::uint32_t i = 0; i < faces->count; ++i) {
            const std::uint32_t face = faces->first_face + i;
            vk.begin_point_shadow(frame, faces->slot, face, true);
            zone.draw_point_shadow(frame, l.position, l.radius, reach.chunks, face);
            vk.end_point_shadow(frame);
        }
        if (layered) vk.end_point_shadow_layers(frame);
        shadows.finish_cube_faces(faces->count, reach.cutouts, reach.moving);
        drawn = true;
    }
    // A whole number of occluder cells a face, or the read would make none and be asked for again each frame.
    if (vk.point_shadow_size() % kPointShadowOccluderCells == 0)
        if (auto slot = shadows.unread_slot())
            drawn |= vk.read_point_shadow(frame, *slot, shadows.slots()[*slot].build);
    // The lights that move (PointShadows::set_dynamic): their whole cube each frame they are in view, the zone, the
    // placed objects and the characters but the ones they sit inside.
    for (std::uint32_t k = 0; k < shadows.dynamic_slots().size(); ++k) {
        const PointShadows::DynamicSlot& d = shadows.dynamic_slots()[k];
        if (!d.used) continue;
        // Out of view: its cube keeps old depths until a pixel can read it again, when it is drawn that frame.
        if (view_proj && !point_shadow_in_view(*view_proj, d.position, d.radius)) continue;
        drawn = true;
        const std::uint32_t cube = shadows.dynamic_cube(k);
        zone.point_reach(d.position, d.radius, reach);
        const DebugLabel label(frame.cmd, "light cube (moving light)");
        const bool layered = vk.begin_point_shadow_layers(frame, cube * kPointShadowFaces, kPointShadowFaces, true);
        for (std::uint32_t face = 0; face < kPointShadowFaces; ++face) {
            vk.begin_point_shadow(frame, cube, face, true);
            zone.draw_point_shadow(frame, d.position, d.radius, reach.chunks, face);
            if (objects) objects->draw_point_shadow(frame, d.position, d.radius, face);
            if (actors) actors->draw_point_shadow(frame, d.position, d.radius, face, d.skip_spawn, d.skip_around);
            vk.end_point_shadow(frame);
        }
        if (layered) vk.end_point_shadow_layers(frame);
    }
    // Each live cube starts as the cache. Outside what the last drawing over it touched it still holds it: only that is
    // copied back. All before the first is drawn over, so that one rendering can hold them all.
    // Keep the last draw's touched rectangles while the lamp is out of view. They restore the cache
    // before drawing the current casters on return, or mark_built asks for the whole new cache.
    std::uint32_t first_live = std::numeric_limits<std::uint32_t>::max(), end_live = 0;
    for (std::uint32_t slot = 0; slot < shadows.slot_count(); ++slot) {
        const PointShadows::Slot& s = shadows.slots()[slot];
        if (!s.live_in_view(lights, view_proj)) continue;
        const std::uint32_t live = shadows.cube_of(slot);
        first_live = std::min(first_live, live);
        end_live = std::max(end_live, live + 1);
        const DebugLabel label(frame.cmd, "light cube (live, cache)");
        vk.copy_point_shadow(frame, slot, live, s.touched);
    }
    if (first_live >= end_live) {
        if (drawn) vk.share_point_shadows(frame);
        return;
    }
    const bool layered = vk.begin_point_shadow_layers(frame, first_live * kPointShadowFaces,
                                                      (end_live - first_live) * kPointShadowFaces, false);
    // A zone can have moving scenery even in a viewer with no actors or placed objects.
    for (std::uint32_t slot = 0; slot < shadows.slot_count(); ++slot) {
        const PointShadows::Slot& s = shadows.slots()[slot];
        if (!s.live_in_view(lights, view_proj)) continue;
        const auto& l = lights[static_cast<std::size_t>(s.light)];
        const std::uint32_t live = shadows.cube_of(slot);
        // The cache as it is now: a slot redrawn above has none yet.
        const auto occluder = shadows.occluder(slot, zone.shadow_texture_ms());
        const DebugLabel label(frame.cmd, "light cube (live)");
        PointShadowTouched touched = PointShadowTouched::none(vk.point_shadow_size());
        for (std::uint32_t face = 0; face < kPointShadowFaces; ++face) {
            vk.begin_point_shadow(frame, live, face, false);
            zone.draw_point_shadow(frame, l.position, l.radius, s.moving, face, &touched);
            if (actors)
                actors->draw_point_shadow(frame, l.position, l.radius, face, 0, false, occluder, &touched, true);
            if (objects) objects->draw_point_shadow(frame, l.position, l.radius, face, &touched);
            vk.end_point_shadow(frame);
        }
        shadows.set_touched(slot, touched);
    }
    if (layered) vk.end_point_shadow_layers(frame);
    vk.share_point_shadows(frame);
}

} // namespace hailstone::render
