#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "render/rhi.h"

struct ImDrawData;
struct ImTextureData;
namespace hailstone::render { class Renderer; }

namespace hailstone::ui {

// One ImGui context and one renderer. The owner presents the accumulated draws
// before the next append. Renderer keeps resource names stable on device reset.
class ImGuiRenderer {
public:
    explicit ImGuiRenderer(render::Renderer& renderer);
    ~ImGuiRenderer();
    ImGuiRenderer(const ImGuiRenderer&) = delete;
    ImGuiRenderer& operator=(const ImGuiRenderer&) = delete;

    void append(const ImDrawData& data, std::vector<render::rhi::Draw>& draws);
    // Several draw lists' data in one upload (an append drops the last one's mesh), in turn: `part_ends[i]` the draws'
    // count after part i's (the world's live overlays, the HUD, the live foreground: rhi::Hud's range). A null part
    // adds nothing.
    void append(std::span<const ImDrawData* const> parts, std::vector<render::rhi::Draw>& draws,
                std::span<std::size_t> part_ends);

private:
    void update(ImTextureData& texture);
    void destroy(ImTextureData& texture);
    void release_mesh();

    render::Renderer& renderer_;
    std::vector<render::rhi::Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
    std::vector<std::uint8_t> rgba_;
    render::rhi::Buffer vertex_buffer_, index_buffer_;
};

} // namespace hailstone::ui
