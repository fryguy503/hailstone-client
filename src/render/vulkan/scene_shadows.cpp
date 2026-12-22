#include "render/scene_device.h"

#include "core/frame_sections.h"
#include "render/actor_renderer.h"
#include "render/cover_map.h"
#include "render/debug_labels.h"
#include "render/object_renderer.h"
#include "render/scene_recorder.h"
#include "render/zone_renderer.h"

namespace hailstone::render {

void record_shadow_maps(VkContext& vk, const FrameInfo& frame, SceneRecorder* recorder, bool parallel,
                        ZoneRenderer* zone, ActorRenderer* actors, ObjectRenderer* objects, std::uint32_t mask,
                        bool draw_cover, bool draw_water, core::frame_sections::Lap* lap) {
    // The shadow layers: the sun's cascades, then the cover and water maps when they are drawn. With the worker
    // threads, every layer's draws are recorded at once, a renderer's in a lane of its own (its layers in order,
    // on one thread: render/scene_recorder.h), then each layer's rendering executes its buffers in the inline
    // order. Without them, or with display.parallel_record off, they are drawn inline as before.
    std::array<std::uint32_t, kShadowCascades + 2> layers{};
    std::size_t count = 0;
    std::size_t cascade_layers = 0;
    if (mask)
        for (std::uint32_t c = 0; c < kShadowCascades; ++c)
            if (mask & (1u << c)) {
                layers[count++] = c;
                ++cascade_layers;
            }
    if (draw_cover) layers[count++] = kCoverLayer;
    if (draw_water) layers[count++] = kWaterLayer;
    if (count && recorder && recorder->begin_frame(frame, parallel)) {
        auto& shadow_rec = *recorder;
        for (std::uint32_t layer : std::span(layers).first(count)) {
            shadow_rec.add_target({[&vk] { return vk.shadow_inheritance(); },
                                   [&vk, layer](VkCommandBuffer c) { vk.set_shadow_state(c, layer); }});
            if (zone) shadow_rec.add(frame, zone,
                                     [=](const FrameInfo& fr) { zone->draw_shadow(fr, layer); });
            if (layer < kShadowCascades && actors)
                shadow_rec.add(frame, actors, [=](const FrameInfo& fr) {
                    actors->draw_shadow(fr, layer);
                });
            if (objects)
                shadow_rec.add(frame, objects, [=](const FrameInfo& fr) {
                    objects->draw_shadow(fr, layer);
                });
        }
        shadow_rec.record(frame);
        // The capture tools' label of each timed pass (VkContext::gpu_pass), closed by its mark.
        const bool cascades = mask && cascade_layers > 0;
        vk.gpu_pass(frame, cascades ? "sun shadows" : "cover and water maps");
        for (std::size_t i = 0; i < count; ++i) {
            {
                const DebugLabel label(frame.cmd, shadow_layer_label(layers[i]));
                vk.begin_shadow_cascade(frame, layers[i], true);
                shadow_rec.execute(frame, i);
                vk.end_shadow_cascade(frame);
            }
            // Timed between the renderings (the cascades come first in layers).
            if (cascades && i + 1 == cascade_layers) {
                vk.gpu_mark(frame, "sun shadows");
                vk.gpu_pass(frame, "cover and water maps");
            }
        }
        shadow_rec.reset();
        if (lap) lap->mark("shadow layers recorded");
        vk.gpu_mark(frame, "cover and water maps");
    } else {
        vk.gpu_pass(frame, "sun shadows");
        if (mask)
            for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
                if (!(mask & (1u << c))) continue;
                const DebugLabel label(frame.cmd, shadow_layer_label(c));
                vk.begin_shadow_cascade(frame, c);
                if (zone) zone->draw_shadow(frame, c);
                if (actors) actors->draw_shadow(frame, c);
                if (objects) objects->draw_shadow(frame, c);
                vk.end_shadow_cascade(frame);
            }
        if (lap) lap->mark("sun shadows");
        vk.gpu_mark(frame, "sun shadows");
        vk.gpu_pass(frame, "cover and water maps");
        for (std::uint32_t layer : {kCoverLayer, kWaterLayer}) {
            if (!(layer == kCoverLayer ? draw_cover : draw_water)) continue;
            const DebugLabel label(frame.cmd, shadow_layer_label(layer));
            vk.begin_shadow_cascade(frame, layer);
            if (zone) zone->draw_shadow(frame, layer);
            if (objects) objects->draw_shadow(frame, layer);
            vk.end_shadow_cascade(frame);
        }
        if (lap) lap->mark("cover and water maps");
        vk.gpu_mark(frame, "cover and water maps");
    }
}

} // namespace hailstone::render
