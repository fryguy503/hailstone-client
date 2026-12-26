#include "ui/imgui_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <span>
#include <stdexcept>
#include <utility>

#include <imgui.h>
#include <imgui_internal.h>

#include "render/renderer.h"
#include "ui/imgui_draw_texture.h"

namespace hailstone::ui {
namespace {
using namespace render::rhi;
constexpr int kFlags = ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;

// The reset callback is a marker. Each overlay draw already contains its entire state.
void reset_state(const ImDrawList*, const ImDrawCmd*) {}

bool scissor(Draw& draw, const ImDrawData& data, const ImVec4& clip) {
    const auto origin = data.DisplayPos, scale = data.FramebufferScale;
    const float w = data.DisplaySize.x * scale.x, h = data.DisplaySize.y * scale.y;
    const auto x = [&](float v) { return std::clamp((v - origin.x) * scale.x, 0.0f, w); };
    const auto y = [&](float v) { return std::clamp((v - origin.y) * scale.y, 0.0f, h); };
    const auto left = x(clip.x), top = y(clip.y), right = x(clip.z), bottom = y(clip.w);
    if (!(right > left && bottom > top)) return false;
    draw.x = static_cast<std::uint32_t>(left);
    draw.y = static_cast<std::uint32_t>(top);
    draw.width = static_cast<std::uint32_t>(std::ceil(right)) - draw.x;
    draw.height = static_cast<std::uint32_t>(std::ceil(bottom)) - draw.y;
    return true;
}
} // namespace

// A marker too: append reads its data (PlateDepth) and puts it on the draws that follow.
void plate_depth_callback(const ImDrawList*, const ImDrawCmd*) {}

bool is_plate_depth(const ImDrawCmd& cmd) {
    if (!cmd.UserCallback || !cmd.UserCallbackData || cmd.UserCallbackDataSize != static_cast<int>(sizeof(PlateDepth)))
        return false;
    std::uint32_t tag = 0;
    std::memcpy(&tag, static_cast<const char*>(cmd.UserCallbackData) + offsetof(PlateDepth, tag), sizeof(tag));
    return tag == kPlateDepthTag;
}

ImGuiRenderer::ImGuiRenderer(render::Renderer& renderer) : renderer_(renderer) {
    auto& io = ImGui::GetIO();
    io.BackendRendererName = "hailstone_rhi";
    io.BackendRendererUserData = this;
    io.BackendFlags |= kFlags;
    ImGui::GetPlatformIO().DrawCallback_ResetRenderState = reset_state;
}

ImGuiRenderer::~ImGuiRenderer() {
    release_mesh();
    auto& io = ImGui::GetIO();
    // PlatformIO.Textures belongs to the last completed frame. A skipped
    // frame may have retired a page since then, so visit the live lists.
    for (auto* atlas : GImGui->FontAtlases)
        for (auto* texture : atlas->TexList)
            if (texture->BackendUserData == this) destroy(*texture);
    for (auto* texture : GImGui->UserTextures)
        if (texture->BackendUserData == this) destroy(*texture);
    io.BackendFlags &= ~kFlags;
    io.BackendRendererName = nullptr;
    io.BackendRendererUserData = nullptr;
    ImGui::GetPlatformIO().ClearRendererHandlers();
}

void ImGuiRenderer::release_mesh() {
    renderer_.release(std::exchange(vertex_buffer_, {}));
    renderer_.release(std::exchange(index_buffer_, {}));
}

void ImGuiRenderer::destroy(ImTextureData& texture) {
    if (texture.BackendUserData == this) renderer_.release(Texture{texture.GetTexID()});
    texture.BackendUserData = nullptr;
    texture.SetTexID(ImTextureID_Invalid);
    texture.SetStatus(ImTextureStatus_Destroyed);
}

void ImGuiRenderer::update(ImTextureData& texture) {
    if (texture.Status == ImTextureStatus_WantDestroy) {
        destroy(texture);
        return;
    }
    if (texture.Status != ImTextureStatus_WantCreate && texture.Status != ImTextureStatus_WantUpdates) return;
    if (!texture.Pixels || texture.Width <= 0 || texture.Height <= 0)
        throw std::runtime_error("Empty ImGui atlas");
    const auto width = static_cast<std::uint32_t>(texture.Width);
    const auto height = static_cast<std::uint32_t>(texture.Height);
    const auto count = std::size_t{width} * height;
    const std::uint8_t* pixels = texture.Pixels;
    if (texture.Format == ImTextureFormat_Alpha8) {
        rgba_.resize(count * 4, 255);
        for (std::size_t i = 0; i < count; ++i) rgba_[4 * i + 3] = pixels[i];
        pixels = rgba_.data();
    }
    // v1 textures are immutable. Keep the old page until the full replacement
    // succeeds. Draw commands refer to the atlas page and read its new ID below.
    const auto next = renderer_.texture(width, height, std::as_bytes(std::span(pixels, count * 4)));
    if (texture.BackendUserData == this) renderer_.release(Texture{texture.GetTexID()});
    texture.BackendUserData = this;
    texture.SetTexID(next.id);
    texture.SetStatus(ImTextureStatus_OK);
}

void ImGuiRenderer::append(const ImDrawData& data, std::vector<Draw>& draws) {
    const ImDrawData* parts[] = {&data};
    append(parts, draws, {});
}

void ImGuiRenderer::append(std::span<const ImDrawData* const> parts, std::vector<Draw>& draws,
                           std::span<std::size_t> part_ends) {
    release_mesh();
    const auto start = draws.size();
    for (auto& end : part_ends) end = start;
    const ImDrawData* shape = nullptr; // the part whose display (size, position, scale) the draws are placed in
    int vertex_count = 0, index_count = 0;
    for (const auto* data : parts) {
        if (!data) continue;
        if (data->Textures)
            for (auto* texture : *data->Textures) update(*texture);
        if (data->TotalVtxCount <= 0 || data->TotalIdxCount <= 0 || data->DisplaySize.x <= 0 ||
            data->DisplaySize.y <= 0 || data->FramebufferScale.x <= 0 || data->FramebufferScale.y <= 0)
            continue;
        if (!shape) shape = data;
        vertex_count += data->TotalVtxCount;
        index_count += data->TotalIdxCount;
    }
    if (!shape) return;

    // One upload of each kind for the entire UI, every part's lists in turn. ImDrawIdx stays relative to its own list
    // and VtxOffset, including meshes that crossed a 16-bit boundary.
    vertices_.clear();
    indices_.clear();
    vertices_.reserve(static_cast<std::size_t>(vertex_count));
    indices_.reserve(static_cast<std::size_t>(index_count));
    const auto drawn = [](const ImDrawData* data) { return data && data->TotalVtxCount > 0 && data->TotalIdxCount > 0; };
    for (const auto* data : parts) {
        if (!drawn(data)) continue;
        for (const auto* list : data->CmdLists) {
            for (const ImDrawVert& v : list->VtxBuffer) {
                vertices_.push_back({v.pos.x, v.pos.y, 0.5f, v.uv.x, v.uv.y,
                                     static_cast<std::uint8_t>(v.col >> IM_COL32_R_SHIFT),
                                     static_cast<std::uint8_t>(v.col >> IM_COL32_G_SHIFT),
                                     static_cast<std::uint8_t>(v.col >> IM_COL32_B_SHIFT),
                                     static_cast<std::uint8_t>(v.col >> IM_COL32_A_SHIFT)});
            }
            for (ImDrawIdx index : list->IdxBuffer) indices_.push_back(index);
        }
    }
    vertex_buffer_ = renderer_.frame_vertices(vertices_);
    index_buffer_ = renderer_.frame_indices(indices_);
    Draw draw{};
    draw.vertices = vertex_buffer_;
    draw.indices = index_buffer_;
    draw.blend = Blend::Overlay;
    draw.transform[0] = 2.0f / shape->DisplaySize.x;
    draw.transform[5] = -2.0f / shape->DisplaySize.y;
    draw.transform[10] = draw.transform[15] = 1.0f;
    draw.transform[12] = -1.0f - shape->DisplayPos.x * draw.transform[0];
    draw.transform[13] = 1.0f - shape->DisplayPos.y * draw.transform[5];
    std::uint32_t base_vertex = 0, base_index = 0;
    for (std::size_t part = 0; part < parts.size(); ++part) {
        const auto* data = parts[part];
        if (drawn(data)) {
            for (const auto* list : data->CmdLists) {
                // A plate's mark lasts to its reset, within its own list.
                std::fill(std::begin(draw.light), std::end(draw.light), 0.0f);
                for (const ImDrawCmd& cmd : list->CmdBuffer) {
                    if (cmd.UserCallback) {
                        const bool reset = cmd.UserCallback == reset_state
#ifndef IMGUI_DISABLE_OBSOLETE_FUNCTIONS
                                           || cmd.UserCallback == ImDrawCallback_ResetRenderState
#endif
                            ;
                        // A plate's mark before the reset: the two may be one function (PlateDepth).
                        if (is_plate_depth(cmd)) {
                            PlateDepth plate;
                            std::memcpy(&plate, cmd.UserCallbackData, sizeof(plate));
                            std::copy(std::begin(plate.light), std::end(plate.light), std::begin(draw.light));
                        } else if (reset) {
                            std::fill(std::begin(draw.light), std::end(draw.light), 0.0f);
                        } else {
                            cmd.UserCallback(list, &cmd);
                        }
                        continue;
                    }
                    if (!cmd.ElemCount || !scissor(draw, *data, cmd.ClipRect)) continue;
                    // Cached lists can retain an old atlas pointer or a retired image.
                    const auto& ref = cmd.TexRef;
                    const auto id = !ref._TexData ? ref._TexID :
                        imgui_draw_texture(ref, data->Textures, [this](const ImTextureData& t) {
                            return t.BackendUserData == this ? t.GetTexID() : ImTextureID_Invalid;
                        });
                    draw.texture = {id};
                    if (!renderer_.has_texture(draw.texture)) continue;
                    draw.vertex_offset = static_cast<std::int32_t>(base_vertex + cmd.VtxOffset);
                    draw.first_index = base_index + cmd.IdxOffset;
                    draw.index_count = cmd.ElemCount;
                    draws.push_back(draw);
                }
                base_vertex += static_cast<std::uint32_t>(list->VtxBuffer.Size);
                base_index += static_cast<std::uint32_t>(list->IdxBuffer.Size);
            }
        }
        if (part < part_ends.size()) part_ends[part] = draws.size();
    }
}

} // namespace hailstone::ui
