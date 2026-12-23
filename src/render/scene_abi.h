#pragma once

#include <cstdint>
#include <type_traits>

namespace hailstone::render {

// The interface between the client and a renderer module. Both are one build: they share C++ classes, so the client
// refuses a module from any other build (renderer_module.h).

// The module calls these operations synchronously on the recording thread. Their captures live in the caller.
class SceneJob {
public:
    SceneJob() = default;
    template<class F> requires (!std::is_same_v<std::remove_cv_t<F>, SceneJob>)
    SceneJob(F& fn)
        : data_(&fn), call_([](const void* data) { (*static_cast<const F*>(data))(); }) {}
    void operator()() const { if (call_) call_(data_); }

private:
    const void* data_ = nullptr;
    void (*call_)(const void*) = nullptr;
};

struct SceneSetup {
    SceneJob lighting, previews, clouds, reflection, begin;
};

struct SceneLayout {
    bool modern = false;
    bool blends_background = false;
    bool background_after_depth = false;
    bool late_colour = false;
    bool viewer = false; // The viewer includes grass in its opaque water snapshot.
};

struct SceneJobs {
    SceneJob background, depth, colour, objects, actors, markers, snapshot, foliage, translucent, effects, finish;
};

struct SceneServices;

struct SceneApi {
    // Every version starts with these three, so that a refusal can say what it found.
    std::uint32_t version;
    const char* build; // HAILSTONE_BUILD_VERSION, compiled into the module itself (not the shared runtime's)
    const char* name;  // "vulkan" or "metal": the file is hailstone_<name>
    void (*prepare)(const SceneSetup&);
    void (*record)(const SceneLayout&, const SceneJobs&);
    const SceneServices& (*services)();
};

// Raised when SceneApi changes shape. The build check covers every other change.
inline constexpr std::uint32_t kSceneVersion = 4;
inline constexpr const char* kSceneSymbol = "hailstone_scene";
using SceneEntry = const SceneApi* (*)() noexcept;

} // namespace hailstone::render
