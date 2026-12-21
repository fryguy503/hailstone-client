#pragma once

#include <filesystem>
#include <memory>
#include <string_view>

#include "render/rhi.h"
#include "render/scene_abi.h"

namespace hailstone::render {

// Keep the module alive until its last device has been destroyed. A move transfers the
// library and its table together, so references to the table survive the move.
class RendererModule {
public:
    // directory is the installation's renderers folder. Only the selected file is loaded.
    static RendererModule load(const std::filesystem::path& directory, std::string_view name);
    static RendererModule builtin(const rhi::Backend& backend, std::string_view name);

    ~RendererModule();
    RendererModule(RendererModule&&) noexcept;
    RendererModule& operator=(RendererModule&&) noexcept;
    RendererModule(const RendererModule&) = delete;
    RendererModule& operator=(const RendererModule&) = delete;

    const rhi::Backend& backend() const;
    const SceneApi* scene() const;

private:
    struct State;
    explicit RendererModule(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

} // namespace hailstone::render
