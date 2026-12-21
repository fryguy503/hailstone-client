#include "render/scene_abi.h"
#include "render/rhi.h"

namespace {
using namespace hailstone::render::rhi;

Device* create(const DeviceOptions&, Error& error) {
    // A call into the library after the module has moved must still reach this function.
    error.text[0] = '!';
    return nullptr;
}

void destroy(Device*) {}

const Backend fixture{kAbi, sizeof(Backend), "fixture", create, destroy, Surface::Native};
} // namespace

#if defined(_WIN32)
#define HAILSTONE_FIXTURE_EXPORT extern "C" __declspec(dllexport)
#else
#define HAILSTONE_FIXTURE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

HAILSTONE_FIXTURE_EXPORT const hailstone::render::rhi::Backend* hailstone_renderer_v4() noexcept {
    return &fixture;
}

// A mismatched native scene interface must only affect a Vulkan selection.
HAILSTONE_FIXTURE_EXPORT const hailstone::render::SceneApi* hailstone_vulkan_scene_v3() noexcept {
    using namespace hailstone::render;
    static constexpr SceneApi incomplete{kSceneVersion, [](const SceneSetup&) {},
        [](const SceneLayout&, const SceneJobs&) {}, nullptr};
    return &incomplete;
}
