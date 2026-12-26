#include "render/scene_abi.h"

#include "build_info.inc" // generated: this module's own stamp, whatever runtime library is beside it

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
#ifdef HAILSTONE_METAL_MODULE
    // What follows the snapshot is drawn over the resolved scene with one sample (VkContext::begin_scene_rendering):
    // the grass, opaque with hard edges, belongs before it. The depth copy then holds it, for the water and particles.
    const bool grass_early = layout.modern && !layout.viewer;
#else
    const bool grass_early = false;
#endif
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
    if (grass_early) jobs.foliage();
    if (layout.modern) jobs.snapshot();
    if (!layout.viewer && !grass_early) jobs.foliage();
    jobs.translucent();
    jobs.effects();
    jobs.finish();
}

#ifdef HAILSTONE_METAL_MODULE
constexpr const char* name = "metal";
#else
constexpr const char* name = "vulkan";
#endif
constexpr SceneApi scene{kSceneVersion, HAILSTONE_BUILD_VERSION, name, prepare, record, scene_services};

} // namespace
} // namespace hailstone::render

HAILSTONE_RENDER_EXPORT const hailstone::render::SceneApi* hailstone_scene() noexcept {
    return &hailstone::render::scene;
}
