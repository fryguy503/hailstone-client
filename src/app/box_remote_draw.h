#pragma once

// The display drawing a box's windows (docs/research/headless-boxes.md "Which windows are the box's", piece 3): the
// box's own ImGui textures (its fonts) made here as ImGui user textures, which the renderer makes and changes as it
// does its own atlas, and the last frame's draw lists put into one of the display's (between the 3D view and its own
// windows). The pictures the box names are the display's own (ui::UiTextures::resolve). Frame thread only.

#include <cstdint>
#include <map>
#include <memory>
#include <vector>

struct ImDrawList;
struct ImTextureData;

namespace hailstone::ui { class UiTextures; }

namespace hailstone::app {

class BoxRemoteUi;

class BoxRemoteDraw {
public:
    BoxRemoteDraw() = default;
    // Its textures stay registered until the renderer is shut down (it destroys them then): the owner declares this
    // before its ImGuiLayer, so it goes after.
    ~BoxRemoteDraw();
    BoxRemoteDraw(const BoxRemoteDraw&) = delete;
    BoxRemoteDraw& operator=(const BoxRemoteDraw&) = delete;

    // The box's textures as they are now: made, changed, let go. True when any changed (the HUD repaints).
    bool sync(const BoxRemoteUi& remote);
    // The last frame into `list`, each draw with its texture (one not made yet, or a picture the display cannot load,
    // is left out): its windows under the display's own when `top` is false, those drawn over them (its menus, popups
    // and tooltips: net::box::UiWindow::top) when true. Draws left out are counted over both.
    void draw(ImDrawList& list, const BoxRemoteUi& remote, ui::UiTextures* pictures, bool top = false);
    // No box shown: every texture let go (the renderer destroys each once no frame uses it).
    void clear();
    // The textures let go of that the renderer has destroyed, unregistered and freed: every frame, a box shown or not.
    void reap();
    std::size_t textures() const { return made_.size(); }
    std::size_t draws_left_out() const { return left_out_; }

private:
    struct Made {
        std::unique_ptr<ImTextureData> texture;
        std::uint64_t revision = 0;
    };
    std::map<std::uint32_t, Made> made_;
    std::vector<std::unique_ptr<ImTextureData>> retiring_;
    std::size_t left_out_ = 0;
    void retire(std::unique_ptr<ImTextureData> texture);
};

} // namespace hailstone::app
