// A renderer module from another build of the client: a complete table apart from the build it names.
#include "render/scene_abi.h"

#if defined(_WIN32)
#define HAILSTONE_FIXTURE_EXPORT extern "C" __declspec(dllexport)
#else
#define HAILSTONE_FIXTURE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace hailstone::render {
struct SceneServices {};
}

HAILSTONE_FIXTURE_EXPORT const hailstone::render::SceneApi* hailstone_scene() noexcept {
    using namespace hailstone::render;
    static constexpr SceneApi api{kSceneVersion, "0.0.1 (fixture)", "fixture", [](const SceneSetup&) {},
                                  [](const SceneLayout&, const SceneJobs&) {}, []() -> const SceneServices& {
                                      static const SceneServices services;
                                      return services;
                                  }};
    return &api;
}
