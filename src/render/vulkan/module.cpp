#include "render/vulkan/backend.h"

#include "render/scene_abi.h"

#if defined(_WIN32)
#define HAILSTONE_RENDER_EXPORT extern "C" __declspec(dllexport)
#else
#define HAILSTONE_RENDER_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace hailstone::render {

const SceneServices& scene_services();

namespace {

void prepare(const SceneSetup& jobs) {
    jobs.lighting();
    jobs.previews();
    jobs.clouds();
    jobs.reflection();
    jobs.begin();
}

void record(const SceneLayout& layout, const SceneJobs& jobs) {
    // WLD details blend over uncovered samples. They need sky below
    // them, after a depth prepass where possible. Never draw it twice.
    const bool after_depth = layout.modern && layout.background_after_depth;
    const bool first = !layout.modern || (layout.blends_background && !after_depth);
    const bool late = layout.modern && layout.late_colour;
    if (first) jobs.background();
    jobs.depth();
    if (after_depth) jobs.background();
    if (!late) jobs.colour();
    const bool sky = !first && !after_depth;
    if (sky && !layout.viewer) jobs.background();
    jobs.objects();
    jobs.actors();
    if (late) jobs.colour();
    jobs.markers();
    if (layout.viewer) {
        if (layout.modern) jobs.foliage();
        if (sky) jobs.background();
    }
    // Finish the opaque world before depth readers and blended draws.
    if (layout.modern) jobs.snapshot();
    if (!layout.viewer) jobs.foliage();
    jobs.translucent();
    jobs.effects();
    jobs.finish();
}

constexpr SceneApi scene{kSceneVersion, prepare, record, scene_services};

} // namespace
} // namespace hailstone::render

HAILSTONE_RENDER_EXPORT const hailstone::render::rhi::Backend* hailstone_renderer_v4() noexcept {
    return &hailstone::render::rhi::vulkan_backend();
}

HAILSTONE_RENDER_EXPORT const hailstone::render::SceneApi* hailstone_vulkan_scene_v3() noexcept {
    return &hailstone::render::scene;
}
