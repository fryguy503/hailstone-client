#include "app/nameplate_module.h"

#include <imgui.h>

#include "render/rhi.h"
#include "ui/imgui_renderer.h"

namespace hailstone::app {

namespace {

// The plates for a renderer module that tests them against the scene's depth (rhi::kDepthTestsPlates), as the Vulkan
// renderer's (nameplate_vulkan.cpp): before a plate's text a draw callback marks it with its depth
// (ui::plate_depth_callback, rhi::kPlateSurface), and the module draws it with the Vulkan renderer's own shaders
// (shaders/plate_depth.*), hidden wherever the scene is nearer, pixel by pixel, in the frame it is drawn. No line of
// sight is cast for them.
class ModuleNameplates final : public NameplateLayer {
public:
    ModuleNameplates() { usable_ = true; }
    void begin(const render::FrameInfo&, ImDrawList* dl, const glm::vec4& view, float near_plane, float far_plane,
               double animation_time) override {
        dl_ = dl;
        animation_time_ = animation_time;
        const ImVec2 fb = ImGui::GetIO().DisplayFramebufferScale;
        view_ = glm::vec4(view.x * fb.x, view.y * fb.y, view.z * fb.x, view.w * fb.y);
        // As VulkanNameplates: view depth = y / (d + x) of the reverse depth d, which is 1 - the module's (rhi.h).
        depth_terms_ = {near_plane / (far_plane - near_plane), far_plane * near_plane / (far_plane - near_plane)};
    }

private:
    bool bind_depth(const NameplateText& plate) override {
        ui::PlateDepth mark;
        float* l = mark.light;
        l[0] = view_.x;
        l[1] = view_.y;
        l[2] = view_.z;
        l[3] = view_.w;
        l[4] = depth_terms_.x;
        l[5] = depth_terms_.y;
        l[6] = plate.depth;
        l[7] = 3.0f; // the margin VulkanNameplates gives
        l[8] = occluded_alpha_;
        l[15] = render::rhi::kPlateSurface;
        dl_->AddCallback(&ui::plate_depth_callback, &mark, sizeof(mark)); // ImGui keeps a copy of the data
        return true;
    }

    glm::vec4 view_{0.0f};
    glm::vec2 depth_terms_{0.0f};
};

} // namespace

std::unique_ptr<NameplateLayer> make_module_nameplates() { return std::make_unique<ModuleNameplates>(); }

} // namespace hailstone::app
