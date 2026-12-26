#pragma once

// Draws the name plates over the 3D view, hidden wherever the scene is nearer than the plate (docs/graphics.md "Name
// plates"). The client's draw_nameplates and the viewer's --plate-test both draw through it. ImGui has no depth test,
// so each plate's text runs through a pipeline of ours (shaders/plate_depth.*) that tests every pixel against the
// scene's depth, bound by ImGui draw callbacks: same frame, pixel exact.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <imgui.h>

#include "game/nameplate_style.h"
#include "app/nameplate_canvas_painter.h"

namespace hailstone::render { struct FrameInfo; }

namespace hailstone::app {

// One plate: a name, and what goes under it.
struct NameplateText {
    glm::vec2 pos{0.0f};            // window pixels (ImGui's): the middle of the name, its top edge
    float depth = 0.0f;             // the head's view depth, the distance along the view direction
    std::string name;
    std::vector<std::string> lines; // under the name, one a line: an NPC's owner, a player's guild
    ImU32 color = IM_COL32_WHITE;
    bool target = false;            // drawn last, never faded by the names over it
    bool through_walls = false;     // never hidden by the scene (the target's, option target_plate_through_walls)
    bool highlight = false;         // the dark plate, edge and marker (the target's, option target_plate_highlight)
    float alpha = 1.0f;             // 0..1 on everything drawn (an overlapped name fades, game/nameplate_overlap.h)
    float scale = 1.0f;             // on the style's size (option plate_far_scale, game::plate_distance_factor)
    std::optional<game::NameplateCanvasModel> canvas;
    const game::NameplateCanvasModel* overlay = nullptr; // borrowed from this frame's submissions until paint
};

// How every plate's text is drawn (game/nameplate_style.h): the defaults are ImGui's current font at its size with a
// drop shadow, the look before the options.
struct NameplateDrawStyle {
    ImFont* font = nullptr;         // nullptr: ImGui's current font
    float size = 0.0f;              // ImGui pixels; 0: the font's own size
    bool faux_bold = false;         // each letter struck twice, a pixel apart (a face with no bold file)
    game::PlateEdge edge = game::PlateEdge::Shadow;
    float tag_scale = 1.0f;         // the lines under the name, on the name's size
    NameplateCanvasPaintStyle canvas;
};

class NameplateLayer {
public:
    NameplateLayer() = default; // Plain labels without the optional scene depth pass.
    virtual ~NameplateLayer() = default;
    NameplateLayer(const NameplateLayer&) = delete;
    NameplateLayer& operator=(const NameplateLayer&) = delete;

    // Starts a frame of plates on `dl`; `view`: the 3D view in window pixels (x, y, width, height), `near_plane` and
    // `far_plane` the projection's (they give the scene's view depth from its depth buffer).
    virtual void begin(const render::FrameInfo&, ImDrawList* dl, const glm::vec4&, float, float,
                       double animation_time) {
        dl_ = dl;
        animation_time_ = animation_time;
    }
    bool draw(const NameplateText& plate);
    // The name's box under pos: the widest line by the lines' height (what the overlap rules measure).
    glm::vec2 size_of(const NameplateText& plate) const;
    glm::vec4 bounds_of(const NameplateText& plate) const;
    // The same from a size_of already taken for this plate, so it is not measured twice.
    glm::vec4 bounds_of(const NameplateText& plate, glm::vec2 size) const;
    bool supports_canvas() const { return usable_ && depth_test_; }
    // The plates are hidden by the scene's depth (Vulkan's layer, a module's with rhi::kDepthTestsPlates); else the
    // client hides each by its line of sight (ClientApp::visible_head).
    bool tests_depth() const { return usable_ && depth_test_; }
    // From the next draw (the client's, set each frame from its options).
    void set_style(const NameplateDrawStyle& style) { style_ = style; }
    // Off: plates are drawn plain (the viewer's --plate-test-no-depth, the reference of its comparison).
    void set_depth_test(bool on) { depth_test_ = on; }
    // The alpha where the scene hides text: 0 (the viewer's default) drops it; only the viewer's test sets it.
    void set_occluded_alpha(float alpha) { occluded_alpha_ = alpha; }

protected:
    virtual bool bind_depth(const NameplateText&) { return false; }
    bool usable_ = false;
    float occluded_alpha_ = 0.0f;
    ImDrawList* dl_ = nullptr;
    double animation_time_ = 0.0;

private:
    bool paint(const NameplateText& plate) const;
    ImFont* font() const;
    float name_size(const NameplateText& plate) const; // the name's text size in ImGui pixels

    bool depth_test_ = true;
    NameplateDrawStyle style_;
};

} // namespace hailstone::app
