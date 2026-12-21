#pragma once

#include <cstdint>
#include <type_traits>

namespace hailstone::render {

// Optional same-build scene extension. The module calls these operations
// synchronously on the recording thread. Their captures live in the caller.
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
    std::uint32_t version;
    void (*prepare)(const SceneSetup&);
    void (*record)(const SceneLayout&, const SceneJobs&);
    const SceneServices& (*services)();
};

inline constexpr std::uint32_t kSceneVersion = 3;
using SceneEntry = const SceneApi* (*)() noexcept;

} // namespace hailstone::render
