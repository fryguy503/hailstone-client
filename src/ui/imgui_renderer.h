#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "render/rhi.h"

struct ImDrawData;
struct ImDrawList;
struct ImDrawCmd;
struct ImTextureData;
namespace hailstone::render { class Renderer; }

namespace hailstone::ui {

// One ImGui context and one renderer. The owner presents the accumulated draws
// before the next append. Renderer keeps resource names stable on device reset.
// A name plate's text for a module that depth-tests it (rhi::kDepthTestsPlates): a draw callback whose data is the
// plate's rhi::Draw::light (rhi::kPlateSurface), added before the plate's draws (app/nameplate_module.cpp). The draws
// after it carry that light until ImGui's reset callback; ImGuiRenderer runs no code for it.
//
// It is known by its data (the size and `tag`), not by the callback's address alone: plate_depth_callback and the reset
// callback are both empty, and MSVC's release link (/OPT:ICF) folds them into one function, so every plate's mark was
// taken for a reset and its text drawn plain.
inline constexpr std::uint32_t kPlateDepthTag = 0x504c4154; // "PLAT"
struct PlateDepth {
    float light[16]{};
    std::uint32_t tag = kPlateDepthTag;
};
// Whether a draw command is a plate's mark (PlateDepth), whatever function it names.
bool is_plate_depth(const ImDrawCmd& cmd);
void plate_depth_callback(const ImDrawList*, const ImDrawCmd*);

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
