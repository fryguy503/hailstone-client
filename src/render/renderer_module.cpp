#include "render/renderer_module.h"

#include <stdexcept>
#include <string>
#include <utility>

#include "core/path_utf8.h"
#include "platform/shared_library.h"
#include "render/scene_abi.h"

namespace hailstone::render {
namespace {

void check_name(std::string_view name) {
    if (name.empty() || name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string_view::npos)
        throw std::runtime_error("Invalid renderer name. Use lowercase ASCII letters, digits and underscores.");
}

} // namespace

struct RendererModule::State {
    platform::SharedLibrary library;
    std::string name;
    rhi::Backend table{};
    const SceneApi* scene = nullptr;

    State(platform::SharedLibrary loaded, const rhi::Backend* source, std::string_view expected)
        : library(std::move(loaded)), name(expected) {
        // Read only the header until we know the complete table is present.
        if (!source || source->abi != rhi::kAbi || source->size < sizeof(rhi::Backend))
            throw std::runtime_error("Incompatible renderer ABI for " + name);
        if (expected == "vulkan") {
            const auto query = library.loaded()
                ? reinterpret_cast<SceneEntry>(library.symbol("hailstone_vulkan_scene_v3")) : nullptr;
            scene = query ? query() : nullptr;
            if (!scene || scene->version != kSceneVersion || !scene->prepare || !scene->record || !scene->services)
                throw std::runtime_error("Missing or incompatible hailstone_vulkan_scene_v3. "
                                         "Install the Vulkan renderer that came with this client.");
            if (source->surface != rhi::Surface::Vulkan)
                throw std::runtime_error("Vulkan renderer requires a Vulkan window surface");
        }
        if (!source->name || source->name != expected)
            throw std::runtime_error("Renderer name does not match " + name);
        if (!source->create || !source->destroy)
            throw std::runtime_error("Missing renderer device functions for " + name);
        if (source->surface != rhi::Surface::Native && source->surface != rhi::Surface::Vulkan &&
            source->surface != rhi::Surface::OpenGL && source->surface != rhi::Surface::Metal)
            throw std::runtime_error("Unknown renderer surface for " + name);
        table = *source;
        table.size = sizeof(table);
        table.name = name.c_str();
    }
};

RendererModule::RendererModule(std::unique_ptr<State> state) : state_(std::move(state)) {}
RendererModule::~RendererModule() = default;
RendererModule::RendererModule(RendererModule&&) noexcept = default;
RendererModule& RendererModule::operator=(RendererModule&&) noexcept = default;

RendererModule RendererModule::builtin(const rhi::Backend& backend, std::string_view name) {
    check_name(name);
    return RendererModule(std::make_unique<State>(platform::SharedLibrary{}, &backend, name));
}

RendererModule RendererModule::load(const std::filesystem::path& directory, std::string_view name) {
    check_name(name);
    if (directory.empty()) throw std::runtime_error("Missing renderer directory");
    const auto file = "hailstone_" + std::string(name) + std::string(platform::shared_library_suffix());
    const auto path = std::filesystem::absolute(directory / file);
    platform::SharedLibrary library(path);
    if (!library.loaded())
        throw std::runtime_error("Cannot load renderer " + path_utf8(path) + ": " + library.error());
    const auto symbol = "hailstone_renderer_v" + std::to_string(rhi::kAbi);
    const auto entry = reinterpret_cast<rhi::Entry>(library.symbol(symbol.c_str()));
    if (!entry) throw std::runtime_error("Missing " + symbol + " in " + path_utf8(path));
    const auto* source = entry();
    return RendererModule(std::make_unique<State>(std::move(library), source, name));
}

const SceneApi* RendererModule::scene() const { return state_ ? state_->scene : nullptr; }

const rhi::Backend& RendererModule::backend() const {
    if (!state_) throw std::runtime_error("Renderer module has been moved");
    return state_->table;
}

} // namespace hailstone::render
