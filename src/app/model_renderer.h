#pragma once

// The interactive viewer and the batch share posing, effect simulation, camera placement and capture timing.
// A model renderer owns only the GPU side and the texture caches for those scenes.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "app/model_viewer.h"
#include "render/actor_draw.h"

namespace hailstone { class GameDir; }
namespace hailstone::assets { class CharacterLibrary; struct Zone; }
namespace hailstone::game { class ParticleSystem; struct ViewDistance; }
namespace hailstone::platform { class Window; }
namespace hailstone::render {
struct Daylight;
struct SceneApi;
class RendererChoice;
struct FlyCamera;
struct SceneLighting;
}

namespace hailstone::app {

class ActorEmitters;
class ActorGlows;

struct ModelCapture {
    std::filesystem::path path;
    std::uint32_t max_width = 0;
    std::string comment;
    bool synchronous = false;
    bool generated = false;
    // Videos take the frame's RGBA pixels on the caller's thread before draw returns.
    std::function<void(std::vector<std::byte>, std::uint32_t, std::uint32_t)> sink;

    bool requested() const { return !path.empty() || sink; }
};

// One capture per frame. The final screenshot takes precedence over recording.
inline ModelCapture viewer_capture(const ModelViewerOptions& opts, int frame) {
    ModelCapture capture;
    if (!opts.screenshot.empty() && opts.frames > 0 && frame == opts.frames - 1) {
        capture.path = opts.screenshot;
        capture.generated = opts.screenshot_generated;
    } else if (auto file = record_frame_path(opts.record, frame, opts.record_every)) {
        capture.path = *file;
        capture.max_width = static_cast<std::uint32_t>(std::max(0, opts.record_width));
        capture.synchronous = true;
    } else if (opts.screenshot_generated && !opts.screenshot.empty() && opts.frames > 1 && frame == opts.frames - 2) {
        capture.path = opts.screenshot;
        auto name = capture.path.stem();
        name += "_prev";
        name += capture.path.extension();
        capture.path.replace_filename(name);
    }
    return capture;
}

struct ModelScene {
    platform::Window& window;
    const GameDir& game;
    std::shared_ptr<const assets::CharacterLibrary> library;
    bool validation;
    const ModelViewerOptions* viewer = nullptr; // null in batch mode
    const assets::Zone* zone = nullptr;
};

struct ModelFrame {
    const render::FlyCamera& camera;
    const game::ViewDistance& view;
    std::span<const render::ActorDraw> draws;
    double seconds;
    const game::ParticleSystem* particles = nullptr;
    render::SceneLighting* lighting = nullptr;
    const render::Daylight* sky = nullptr;
    bool report = false;
};

class ModelRenderer {
public:
    virtual ~ModelRenderer() = default;

    // Viewer only. The batch uses its own spell-strip simulation.
    virtual ActorEmitters& emitters() = 0;
    virtual ActorGlows& glows() = 0;
    virtual std::optional<glm::vec3> texture_color(const std::string& name, bool cloud) const = 0;
    // 0: the renderer fits its own shadows (render/portable_effects.h).
    virtual std::uint32_t shadow_size() const { return 0; }

    // Prepare textures outside the frame. A skipped frame has no output, even if capture was requested.
    virtual bool begin(const game::ParticleSystem* particles, bool capture, int& width, int& height) = 0;
    virtual bool draw(const ModelFrame& frame, ModelCapture capture) = 0;
    virtual bool dressed() const = 0;
    virtual void trim() = 0;
};

std::unique_ptr<ModelRenderer> make_model_renderer(render::RendererChoice& choice, const ModelScene& scene);
std::unique_ptr<ModelRenderer> make_scene_model_renderer(const render::SceneApi& api, const ModelScene& scene);

} // namespace hailstone::app
