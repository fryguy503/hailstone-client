#pragma once

#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "platform/window.h"
#include "render/renderer.h"

namespace hailstone::render {

// Select a backend before the window is opened. Vulkan remains the full renderer
// until all passes have been converted. rhi_vulkan exercises the shared path.
class RendererChoice {
public:
    explicit RendererChoice(std::string_view name);
    RendererChoice(std::string_view name, const std::filesystem::path& install);
    struct Option { std::string_view key, label; };
    const std::vector<Option>& menu() const { return menu_; }
    bool portable() const { return module_.has_value(); }
    platform::WindowDesc window(platform::WindowDesc desc) const;
    std::unique_ptr<Renderer> start(platform::Window& window, bool vsync, bool validation);

private:
    std::filesystem::path shaders_;
    std::optional<RendererModule> module_;
    std::vector<Option> menu_{{"vulkan", "Vulkan (default)"}};
};

} // namespace hailstone::render
