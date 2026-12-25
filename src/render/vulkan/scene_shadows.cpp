#include "render/scene_device.h"

#include "core/frame_sections.h"
#include "core/profile.h"
#include "render/actor_renderer.h"
#include "render/cover_map.h"
#include "render/debug_labels.h"
#include "render/object_renderer.h"
#include "render/scene_recorder.h"
#include "render/shadows.h"
#include "render/zone_renderer.h"

namespace hailstone::render {

namespace {
constexpr const char* kSunPass = "sun shadows";
constexpr const char* kCoverPass = "cover and water maps";
} // namespace

void record_shadow_maps(VkContext& vk, const FrameInfo& frame, SceneRecorder* recorder, bool parallel,
                        ZoneRenderer* zone, ActorRenderer* actors, ObjectRenderer* objects, const ShadowMoverPlan* sun,
                        bool draw_cover, bool draw_water, core::frame_sections::Lap* lap) {
    const core::profile::Zone timed("shadow maps");
    // The sun's passes (render/shadows.h ShadowMoverPlan), then the cover and water maps when they are drawn. With the
    // worker threads, every pass's draws are recorded at once, a renderer's in a lane of its own (its passes in order,
    // on one thread: render/scene_recorder.h), then each pass's rendering executes its buffers in the inline order.
    // Without them, or with display.parallel_record off, they are drawn inline.
    std::array<ShadowPass, 2 * kShadowCascades + 2> passes{};
    std::size_t count = 0;
    if (sun)
        for (const ShadowPass& pass : sun->passes) passes[count++] = pass;
    const std::size_t sun_passes = count;
    if (draw_cover) passes[count++] = {kCoverLayer};
    if (draw_water) passes[count++] = {kWaterLayer};
    const auto draws_zone = [](const ShadowPass& pass) { return pass.kind != ShadowPassKind::Movers; };
    const auto draws_actors = [](const ShadowPass& pass) {
        return pass.layer < kShadowCascades && pass.kind != ShadowPassKind::World;
    };
    const bool recorded = count && recorder && recorder->begin_frame(frame, parallel);
    if (recorded) {
        for (const ShadowPass& pass : std::span(passes).first(count)) {
            const std::uint32_t layer = pass.layer;
            const bool movers = pass.kind == ShadowPassKind::Movers;
            recorder->add_target({[&vk] { return vk.shadow_inheritance(); },
                                  [&vk, layer](VkCommandBuffer c) { vk.set_shadow_state(c, layer); },
                                  layer < kShadowCascades ? kSunPass : kCoverPass});
            if (zone && draws_zone(pass))
                recorder->add(frame, zone, [=](const FrameInfo& fr) { zone->draw_shadow(fr, layer); });
            if (actors && draws_actors(pass))
                recorder->add(frame, actors, [=](const FrameInfo& fr) { actors->draw_shadow(fr, layer, movers); });
            if (objects && draws_zone(pass))
                recorder->add(frame, objects, [=](const FrameInfo& fr) { objects->draw_shadow(fr, layer); });
        }
        recorder->record(frame);
    }
    const auto draw_pass = [&](std::size_t i) {
        const ShadowPass& pass = passes[i];
        const std::uint32_t layer = pass.layer;
        const bool movers = pass.kind == ShadowPassKind::Movers;
        const DebugLabel label(frame.cmd, shadow_layer_label(layer));
        vk.begin_shadow_cascade(frame, layer, recorded, movers);
        if (recorded) {
            recorder->execute(frame, i);
        } else {
            if (zone && draws_zone(pass)) zone->draw_shadow(frame, layer);
            if (actors && draws_actors(pass)) actors->draw_shadow(frame, layer, movers);
            if (objects && draws_zone(pass)) objects->draw_shadow(frame, layer);
        }
        vk.end_shadow_cascade(frame);
    };
    // The capture tools' label of each timed pass (VkContext::gpu_pass), closed by its mark. The copies are outside
    // the renderings: what the characters covered goes back first, what they will cover is saved before they are drawn.
    if (lap) lap->begin("sun shadows");
    vk.gpu_pass(frame, kSunPass);
    if (sun) {
        vk.copy_shadow_rects(frame, sun->restore);
        for (std::size_t i = 0; i < sun_passes; ++i) {
            if (i == sun->first_movers) vk.copy_shadow_rects(frame, sun->save);
            draw_pass(i);
        }
        if (sun->first_movers == sun_passes) vk.copy_shadow_rects(frame, sun->save);
    }
    if (lap) lap->mark("sun shadows", "cover and water maps");
    vk.gpu_mark(frame, kSunPass);
    vk.gpu_pass(frame, kCoverPass);
    for (std::size_t i = sun_passes; i < count; ++i) draw_pass(i);
    if (recorded) recorder->reset();
    if (lap) lap->mark("cover and water maps");
    vk.gpu_mark(frame, kCoverPass);
}

} // namespace hailstone::render
