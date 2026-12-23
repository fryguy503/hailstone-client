#pragma once

#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "render/renderer_module.h"

namespace hailstone::platform {
class Window;
struct WindowDesc;
}

namespace hailstone::render {

class Renderer;

inline constexpr std::string_view kDefaultRenderer = "vulkan";

// The chosen renderer loaded, but its window or device could not start (no such GPU, an old driver). run_client starts
// again with Vulkan.
struct RendererStartError : std::runtime_error {
    RendererStartError(std::string_view renderer, const std::string& what)
        : std::runtime_error(what), name(renderer) {}
    std::string name;
};

// The sentence for the player when Vulkan takes the place of renderer `name`.
std::string renderer_notice(std::string_view name);

// The renderer module of this run, loaded before the window is opened: the one asked for (display.renderer or
// --renderer), else Vulkan when that one is missing or does not belong to this build. Without that a saved name whose
// module has gone would stop every later start. Throws when Vulkan itself cannot be used.
class RendererChoice {
public:
    // Profiles from the renderer preview used this key for the Vulkan module.
    static constexpr std::string_view canonical(std::string_view name) {
        return name == "rhi_vulkan" ? kDefaultRenderer : name;
    }

    explicit RendererChoice(std::string_view name); // from the installation's folder
    RendererChoice(std::string_view name, const std::filesystem::path& install);

    // Whether the module draws from a list (start) rather than recording the client's scene (scene).
    bool portable() const { return loaded_.backend != nullptr; }
    const SceneApi& scene() const { return *loaded_.scene; } // not when portable
    std::string_view name() const { return portable() ? loaded_.backend->name : loaded_.scene->name; }
    // A sentence for the player when Vulkan took another renderer's place, else empty.
    const std::string& notice() const { return notice_; }

    // The renderers installed, the default first: for the settings. None is loaded for it.
    struct Option { std::string_view key, label; };
    const std::vector<Option>& menu() const { return menu_; }

    // Each scene renderer gets its own surface. Draw-list modules declare theirs in the backend.
    platform::WindowDesc window(platform::WindowDesc desc) const;
    // That window. Throws RendererStartError when another renderer than Vulkan cannot have one.
    platform::Window open(const platform::WindowDesc& desc) const;
    // The device of a portable renderer. Throws RendererStartError.
    std::unique_ptr<Renderer> start(platform::Window& window, bool vsync, bool validation) const;

private:
    LoadedRenderer loaded_;
    std::vector<Option> menu_;
    std::string notice_;
};

} // namespace hailstone::render
