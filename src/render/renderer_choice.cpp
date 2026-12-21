#include "render/renderer_choice.h"

#include <stdexcept>
#include <utility>

#include "core/log.h"
#include "core/path_utf8.h"
#include "platform/paths.h"
#include "platform/shared_library.h"

namespace hailstone::render {

RendererChoice::RendererChoice(std::string_view name) : RendererChoice(name, platform::install_dir()) {
    shaders_ = platform::shaders_dir();
}

RendererChoice::RendererChoice(std::string_view name, const std::filesystem::path& install)
    : shaders_(install / "shaders") {
    const auto directory = install / "renderers";
    // Build the menu once. Looking for the three known files must never load unselected libraries.
    const auto installed = [&](std::string_view file, Option option) {
        std::error_code ec;
        const auto library = "hailstone_" + std::string(file) + std::string(platform::shared_library_suffix());
        if (std::filesystem::is_regular_file(directory / library, ec)) menu_.push_back(option);
    };
    installed("vulkan", {"rhi_vulkan", "Vulkan module (experimental)"});
    installed("dx12", {"dx12", "Direct3D 12 (experimental)"});
    installed("opengl", {"opengl", "OpenGL (experimental)"});
    if (name != "vulkan") module_ = RendererModule::load(directory, name == "rhi_vulkan" ? "vulkan" : name);
}

platform::WindowDesc RendererChoice::window(platform::WindowDesc desc) const {
    if (!module_) return desc;
    switch (module_->backend().surface) {
    case rhi::Surface::Vulkan: desc.surface = platform::WindowSurface::Vulkan; break;
    case rhi::Surface::OpenGL: desc.surface = platform::WindowSurface::OpenGL; break;
    case rhi::Surface::Native: desc.surface = platform::WindowSurface::Native; break;
    }
    return desc;
}

std::unique_ptr<Renderer> RendererChoice::start(platform::Window& window, bool vsync, bool validation) {
    if (!module_) throw std::logic_error("No renderer module selected");
    const auto shaders = path_utf8(shaders_);
    rhi::DeviceOptions options{};
    options.log = [](std::uint32_t level, const char* bytes, std::uint64_t length) noexcept {
        if (level > 3 || !bytes || length > 65536) return;
        try {
            log::write(static_cast<log::Level>(level), {bytes, static_cast<std::size_t>(length)});
        } catch (...) {
            // A logging failure must never throw into the driver module.
        }
    };
    options.sdl_window = window.sdl_window();
    options.shader_directory = shaders.c_str();
    options.vsync = vsync ? 1 : 0;
    options.validation = validation ? 1 : 0;
    window.framebuffer_size(options.width, options.height);
    log::info("Renderer: {} (portable rendering API v{}, experimental)", module_->backend().name, rhi::kAbi);
    return std::make_unique<Renderer>(std::move(*module_), options);
}

} // namespace hailstone::render
