#pragma once

#include <cstdint>

namespace hailstone::app {

// Why the in-game HUD was painted on a frame (ClientApp::run, --bench's log). Deadline: only the HUD refresh rate's
// own deadline (ui::RefreshSchedule) asks; every other reason repaints at once.
enum class HudPaintReason { FreeRunning, Deadline, Cache, Window, Cursor, Input, GameRequest, Count };

// What decides whether the HUD is kept as a cached image between repaints at all.
struct HudCacheInputs {
    int refresh_fps = 0;          // ui.refresh_fps, normalised (0: uncapped, painted every frame)
    bool ui_visible = false;
    bool in_game = false;         // Screen::InGame with the player ready
    bool settling = false;        // the loading overlay after zone-in
    bool modal = false;           // a client confirmation or a native plugin's consent question
    bool cache_supported = false; // VkContext::hud_cache_supported
};

// The cache serves only a settled in-game screen with no modal question; login, loading and the questions are
// painted every frame.
constexpr bool hud_cache_used(const HudCacheInputs& in) {
    return in.refresh_fps > 0 && in.ui_visible && in.in_game && !in.settling && !in.modal && in.cache_supported;
}

// What can make a cached HUD repaint before its deadline, in the order it is checked.
struct HudPaintInputs {
    bool cache_valid = false;         // VkContext::hud_cache_valid
    bool refresh_unsubmitted = false; // a repaint was recorded on a frame that was not submitted
    bool refresh_pending = false;     // VkContext::hud_cache_refresh_pending (the swapchain or targets were rebuilt)
    std::uint32_t framebuffer_width = 0, framebuffer_height = 0; // the window's
    // The window size the swapchain was made for (VkContext::swapchain_made_for), not its extent: a surface may
    // keep another currentExtent for good, which must not repaint every frame.
    std::uint32_t swapchain_width = 0, swapchain_height = 0;
    bool dragging = false;            // an item, coins, a spell or a hot button on the cursor
    bool close_top_window = false;    // the game asked to close the top window (Escape)
    bool input = false;               // a pad press or release, or ImGuiLayer::needs_refresh
};

constexpr HudPaintReason hud_paint_reason(const HudPaintInputs& in) {
    if (!in.cache_valid || in.refresh_unsubmitted) return HudPaintReason::Cache;
    if (in.refresh_pending || in.framebuffer_width != in.swapchain_width ||
        in.framebuffer_height != in.swapchain_height)
        return HudPaintReason::Window;
    if (in.dragging) return HudPaintReason::Cursor;
    if (in.close_top_window) return HudPaintReason::GameRequest;
    if (in.input) return HudPaintReason::Input;
    return HudPaintReason::Deadline;
}

} // namespace hailstone::app
