#include "render/renderer_module.h"

#include <format>
#include <stdexcept>
#include <utility>
#include <vector>

#include "core/build_info.h"
#include "core/path_utf8.h"
#include "platform/shared_library.h"

#include "build_info.inc" // generated: the client's own stamp (build_version() is the shared runtime library's)

#if defined(__EMSCRIPTEN__)
extern "C" const hailstone::render::rhi::Backend* hailstone_draws() noexcept; // linked in: there are no modules
#endif

namespace hailstone::render {
namespace {

#if !defined(__EMSCRIPTEN__)
// Never destroyed: see load_renderer.
std::vector<platform::SharedLibrary>& kept_modules() {
    static auto* kept = new std::vector<platform::SharedLibrary>;
    return *kept;
}
#endif

// Both tables start with the version, the build and the name.
template <class Api>
std::string problem(const Api* api, std::uint32_t version, bool complete(const Api&), std::string_view name,
                    std::string_view client_build, std::string_view runtime_build) {
    if (runtime_build != client_build)
        return std::format("the shared runtime library is from another build ({}; the client is {})", runtime_build,
                           client_build);
    if (!api) return "it has no renderer interface";
    // Only the version may be read until it is known to be this one.
    if (api->version != version)
        return std::format("it has interface {}, the client needs {}", api->version, version);
    if (!api->build || api->build != client_build)
        return std::format("it is from another build ({}; the client is {})", api->build ? api->build : "unknown",
                           client_build);
    if (!api->name || api->name != name)
        return std::format("it is the renderer \"{}\"", api->name ? api->name : "");
    if (!complete(*api)) return "its interface is incomplete";
    return {};
}

} // namespace

std::string renderer_problem(const SceneApi* api, std::string_view name, std::string_view client_build,
                             std::string_view runtime_build) {
    return problem<SceneApi>(api, kSceneVersion, [](const SceneApi& a) { return a.prepare && a.record && a.services; },
                             name, client_build, runtime_build);
}

std::string renderer_problem(const rhi::Backend* api, std::string_view name, std::string_view client_build,
                             std::string_view runtime_build) {
    return problem<rhi::Backend>(api, rhi::kVersion, [](const rhi::Backend& a) { return a.create && a.destroy; },
                                 name, client_build, runtime_build);
}

#if defined(__EMSCRIPTEN__)
LoadedRenderer load_renderer(const std::filesystem::path&, std::string_view name) {
    LoadedRenderer out;
    out.backend = hailstone_draws();
    if (const auto wrong = renderer_problem(out.backend, name, HAILSTONE_BUILD_VERSION, build_version()); !wrong.empty())
        throw std::runtime_error(std::format("renderer {} cannot be used: {}", name, wrong));
    return out;
}
#else
LoadedRenderer load_renderer(const std::filesystem::path& directory, std::string_view name) {
    // A name, never a path: hailstone.ini and the command line give it.
    if (name.empty() || name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string_view::npos)
        throw std::runtime_error("renderer module: invalid name (lowercase letters, digits and underscores only)");
    if (directory.empty()) throw std::runtime_error("renderer module: no renderers folder");
    const auto path = std::filesystem::absolute(
        directory / ("hailstone_" + std::string(name) + std::string(platform::shared_library_suffix())));
    platform::SharedLibrary library(path);
    if (!library.loaded())
        throw std::runtime_error(std::format("renderer module {} cannot be loaded: {}", path_utf8(path), library.error()));
    LoadedRenderer out;
    std::string wrong;
    if (const auto draws = reinterpret_cast<rhi::Entry>(library.symbol(rhi::kSymbol))) {
        out.backend = draws();
        wrong = renderer_problem(out.backend, name, HAILSTONE_BUILD_VERSION, build_version());
    } else {
        const auto scene = reinterpret_cast<SceneEntry>(library.symbol(kSceneSymbol));
        out.scene = scene ? scene() : nullptr;
        wrong = renderer_problem(out.scene, name, HAILSTONE_BUILD_VERSION, build_version());
    }
    if (!wrong.empty())
        throw std::runtime_error(std::format("renderer module {} cannot be used: {}", path_utf8(path), wrong));
    kept_modules().push_back(std::move(library));
    return out;
}
#endif

} // namespace hailstone::render
