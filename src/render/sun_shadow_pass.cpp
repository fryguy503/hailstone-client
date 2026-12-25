#include "render/sun_shadow_pass.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>

#include "core/log.h"
#include "render/actor_renderer.h"
#include "render/cover_map.h"
#include "render/culling.h"
#include "render/object_renderer.h"
#include "render/scene_lighting.h"
#include "render/zone_renderer.h"

namespace hailstone::render {

namespace {

// HAILSTONE_SHADOW_MOVERS, to compare pictures against: 0, characters make their cascades busy; redraw, the world under
// them is drawn again instead of being put back.
std::string_view movers_setting() {
    static const std::string_view value = [] {
        const char* v = std::getenv("HAILSTONE_SHADOW_MOVERS");
        return std::string_view(v ? v : "");
    }();
    return value;
}

} // namespace

SunShadows::~SunShadows() = default;

void SunShadows::plan(VkContext& vk, const ShadowCamera& camera, const glm::vec3& to_light, float distance,
                      const ZoneRenderer& zone, const ActorRenderer* actors, const ObjectRenderer* objects,
                      const glm::vec4& wind, float frame_dt, SceneLighting& lighting) {
    cache_.set_enabled(vk.scene_options().shadow_keep);
    const std::uint32_t size = vk.shadow_size();
    // Characters are drawn over the kept maps; else they make their cascades busy.
    const bool apart = cache_.enabled() && size >= kShadowMoverMapMin && movers_setting() != "0";
    movers_.set_redraw_worlds(movers_setting() == "redraw");
    // What moves in a cascade: characters drawn with the world make it busy; those drawn over the maps keep their
    // own pace. The strongest motion counts, and a crowd that did not fit (held) or a changed object is busy.
    const auto moving = [&](const Frustum& view) {
        const ShadowMotion motion = zone.shadow_casters_move(view, wind);
        return !apart && actors && actors->casts_in(view) ? ShadowMotion::Busy : motion;
    };
    const auto signature = [&](const Frustum& view) { return objects ? objects->shadow_signature(view) : 0; };
    // The rectangles of the characters draw_layer draws into a cascade with this view and scissor.
    const auto list = [&](std::uint32_t c, const glm::mat4& view_proj, const ShadowRect& scissor) {
        rects_[c].clear();
        if (!actors) return;
        spheres_.clear();
        actors->list_casters(frustum_from(shadow_rect_view(view_proj, scissor, size)), spheres_);
        for (const glm::vec4& s : spheres_)
            rects_[c].push_back(shadow_touch_rect(view_proj, glm::vec3(s), s.w, scissor, size));
    };
    // Before the first drawing everything counts as busy.
    std::array<ShadowCasters, kShadowCascades> casters;
    casters.fill({ShadowMotion::Busy, 0});
    std::array<bool, kShadowCascades> held{};
    if (cache_.enabled() && cache_.valid())
        for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
            const Frustum view = frustum_from(cache_.kept_view(c));
            const std::uint64_t still = signature(view);
            const bool unsettled = objects_[c].step(still);
            if (apart) {
                list(c, cache_.view_proj(c), cache_.scissor(c));
                held[c] = movers_.hold(c, rects_[c], size);
            }
            const ShadowMotion motion = unsettled || held[c] ? ShadowMotion::Busy : moving(view);
            casters[c] = {motion, still};
        }
    ShadowCascades cascades = fit_shadow_cascades(camera, to_light, distance, kShadowCasterReach, size,
                                                  cache_.padding(), cache_.room(casters));
    const std::uint32_t draw = cache_.plan(
        cascades, to_light, size, cover_contents(zone.id(), vk.shadow_generation(), vk.abandoned_frames()), casters,
        wind.z, frame_dt);
    std::array<bool, kShadowCascades> busy{};
    if (cache_.enabled())
        for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
            const Frustum view = frustum_from(cache_.kept_view(c));
            if (draw & (1u << c)) {
                const std::uint64_t still = signature(view);
                objects_[c].redrawn(still);
                const ShadowMotion motion =
                    objects_[c].unsettled() || held[c] ? ShadowMotion::Busy : moving(view);
                busy[c] = motion == ShadowMotion::Busy;
                cache_.note_drawn(c, {motion, still});
            } else {
                busy[c] = casters[c].motion == ShadowMotion::Busy; // drawn before: worked out with this view above
            }
            if (apart) list(c, cascades.view_proj[c], cascades.scissor[c]);
        }
    set_shadows(lighting, cascades, size, camera.position, camera.forward);
    vk.set_shadow_scissors(cascades.scissor);
    if (apart) movers_.plan(draw, busy, rects_, size, work_);
    else movers_.plan_whole(draw, work_);
}

void SunShadows::log_redraws() const {
    const ShadowRedrawCounts& counts = cache_.redraws();
    const auto of = [&](std::uint32_t c, ShadowRedraw why) { return counts.drawn[c][static_cast<std::size_t>(why)]; };
    for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
        std::uint64_t drawn = 0;
        for (const std::uint64_t n : counts.drawn[c]) drawn += n;
        log::info("sun shadows: cascade {} drawn {} of {} frames (view {}, casters {}, sun {}, age {}, busy {}, "
                  "afresh {})",
                  c, drawn, counts.frames, of(c, ShadowRedraw::View), of(c, ShadowRedraw::Casters),
                  of(c, ShadowRedraw::Sun), of(c, ShadowRedraw::Age), of(c, ShadowRedraw::Busy),
                  of(c, ShadowRedraw::Reset));
    }
    const ShadowMoverCounts& m = movers_.counts();
    const double frames = static_cast<double>(std::max<std::uint64_t>(m.frames, 1));
    log::info("sun shadows: a frame {:.2f} whole, {:.2f} world and {:.2f} character passes, {:.0f} texels saved and "
              "{:.0f} put back; {} times the characters did not fit",
              static_cast<double>(m.passes[0]) / frames, static_cast<double>(m.passes[1]) / frames,
              static_cast<double>(m.passes[2]) / frames, static_cast<double>(m.saved_texels) / frames,
              static_cast<double>(m.restored_texels) / frames, m.overflows);
}

} // namespace hailstone::render
