#include "render/renderer_choice.h"

#include <format>

#include "core/log.h"
#include "core/path_utf8.h"
#include "platform/paths.h"
#include "platform/shared_library.h"
#include "platform/window.h"
#include "render/renderer.h"

namespace hailstone::render {

std::string renderer_notice(std::string_view name) {
    return std::format("The renderer \"{}\" cannot be used, so Hailstone is drawing with Vulkan. To stop this message, "
                       "choose Vulkan as the renderer in the settings (display.renderer=vulkan in hailstone.ini).",
                       name);
}

RendererChoice::RendererChoice(std::string_view name) : RendererChoice(name, platform::install_dir()) {}

RendererChoice::RendererChoice(std::string_view name, const std::filesystem::path& install) {
    const auto directory = install / "renderers";
    name = name.empty() ? kDefaultRenderer : canonical(name);
    if (name != kDefaultRenderer) {
        try {
            loaded_ = load_renderer(directory, name);
        } catch (const std::runtime_error& e) {
            log::warn("Renderer \"{}\": {}; using {}", name, e.what(), kDefaultRenderer);
            notice_ = renderer_notice(name);
            name = kDefaultRenderer;
        }
    }
    if (name == kDefaultRenderer) loaded_ = load_renderer(directory, kDefaultRenderer);
    for (const Option option : {Option{kDefaultRenderer, "Vulkan (default)"},
                                Option{"metal", "Metal (experimental)"},
                                Option{"dx12", "Direct3D 12 (experimental)"},
                                Option{"opengl", "OpenGL (experimental)"}}) {
        std::error_code ec;
        const auto file = std::format("hailstone_{}{}", option.key, platform::shared_library_suffix());
        if (std::filesystem::is_regular_file(directory / file, ec)) menu_.push_back(option);
    }
    log::info("Renderer: {}", this->name());
}

platform::WindowDesc RendererChoice::window(platform::WindowDesc desc) const {
    if (!portable()) desc.surface = name() == "metal" ? platform::WindowSurface::Metal : platform::WindowSurface::Vulkan;
    else if (loaded_.backend->surface == rhi::Surface::OpenGL) desc.surface = platform::WindowSurface::OpenGL;
    else desc.surface = platform::WindowSurface::Native;
    return desc;
}

platform::Window RendererChoice::open(const platform::WindowDesc& desc) const {
    if (name() == kDefaultRenderer) return platform::Window(window(desc));
    try {
        return platform::Window(window(desc));
    } catch (const std::runtime_error& e) {
        // A machine with no OpenGL driver has no window for it either.
        throw RendererStartError(name(), std::format("The renderer \"{}\" has no window: {}", name(), e.what()));
    }
}

std::unique_ptr<Renderer> RendererChoice::start(platform::Window& window, bool vsync, bool validation) const {
    rhi::DeviceOptions options{};
    options.log = [](std::uint32_t level, const char* bytes, std::uint64_t length) noexcept {
        if (level > 3 || !bytes || length > 65536) return;
        try {
            log::write(static_cast<log::Level>(level), {bytes, static_cast<std::size_t>(length)});
        } catch (...) {
            // Nothing may be thrown into the module.
        }
    };
    options.sdl_window = window.sdl_window();
    options.vsync = vsync ? 1 : 0;
    options.validation = validation ? 1 : 0;
    window.framebuffer_size(options.width, options.height);
    try {
        return std::make_unique<Renderer>(*loaded_.backend, options);
    } catch (const std::runtime_error& e) {
        throw RendererStartError(name(), std::format("The renderer \"{}\" did not start: {}", name(), e.what()));
    }
}

} // namespace hailstone::render
