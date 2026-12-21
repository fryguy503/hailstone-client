#pragma once

#include <memory>
#include <string_view>
#include <vector>

#include "platform/window.h"
#include "render/renderer.h"

namespace hailstone::render {

// Load only the selected module before the window is opened. Vulkan uses its
// native scene passes, while the other backends use the portable draw list.
class RendererChoice {
public:
    explicit RendererChoice(std::string_view name);
    RendererChoice(std::string_view name, const std::filesystem::path& install);
    static constexpr std::string_view canonical(std::string_view name) {
        return name == "rhi_vulkan" ? "vulkan" : name;
    }
    struct Option { std::string_view key, label; };
    const std::vector<Option>& menu() const { return menu_; }
    bool portable() const { return !scene_; }
    const SceneApi* scene() const { return scene_; }
    platform::WindowDesc window(platform::WindowDesc desc) const;
    std::unique_ptr<Renderer> start(platform::Window& window, bool vsync, bool validation);

private:
    std::filesystem::path shaders_;
    RendererModule module_;
    const SceneApi* scene_;
    std::vector<Option> menu_;
};

} // namespace hailstone::render
