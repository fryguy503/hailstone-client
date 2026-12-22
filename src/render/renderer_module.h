#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "render/rhi.h"
#include "render/scene_abi.h"

namespace hailstone::render {

// A loaded renderer module: the one of its two interfaces that it has. The Vulkan renderer records the client's whole
// scene (scene_abi.h); another takes one list of draws (rhi.h).
struct LoadedRenderer {
    const SceneApi* scene = nullptr;
    const rhi::Backend* backend = nullptr;
};

// Loads hailstone_<name> from `directory` (the installation's renderers folder) and nothing else, and checks that it
// belongs to this build of the client. Throws std::runtime_error saying what is wrong with it.
// An accepted module stays loaded until the process ends: an exception it threw, or an object it made, may outlive
// everything that could own the library.
LoadedRenderer load_renderer(const std::filesystem::path& directory, std::string_view name);

// What is wrong with a module's table for a client of `client_build` whose shared runtime library reports
// `runtime_build`; empty when it fits. load_renderer's check, apart from the files.
std::string renderer_problem(const SceneApi* api, std::string_view name, std::string_view client_build,
                             std::string_view runtime_build);
std::string renderer_problem(const rhi::Backend* api, std::string_view name, std::string_view client_build,
                             std::string_view runtime_build);

} // namespace hailstone::render
