// The paced HUD's decisions (app/hud_refresh.h, ui::detail::queued_input_needs_refresh) and the idle scene work it
// came with: the water draws that make the opaque colour copy needed (ZoneRenderer::water_draw_seen) and an actor's
// parts per pass (ActorRenderer::pass_offsets_of, pass_part_range).
#include <doctest/doctest.h>

#include <vector>

#include <glm/glm.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include "app/hud_refresh.h"
#include "render/actor_renderer.h"
#include "render/culling.h"
#include "render/zone_renderer.h"
#include "ui/imgui_layer.h"

using namespace hailstone;
using app::HudPaintReason;

TEST_CASE("HUD cache: only a settled in-game screen with no question keeps the HUD between repaints") {
    app::HudCacheInputs in;
    in.refresh_fps = 30;
    in.ui_visible = true;
    in.in_game = true;
    in.cache_supported = true;
    CHECK(app::hud_cache_used(in));
    auto without = [&](auto change) {
        app::HudCacheInputs c = in;
        change(c);
        return app::hud_cache_used(c);
    };
    CHECK_FALSE(without([](auto& c) { c.refresh_fps = 0; })); // Uncapped: painted every frame
    CHECK_FALSE(without([](auto& c) { c.ui_visible = false; }));
    CHECK_FALSE(without([](auto& c) { c.in_game = false; })); // login, character select, loading
    CHECK_FALSE(without([](auto& c) { c.settling = true; }));
    CHECK_FALSE(without([](auto& c) { c.modal = true; }));
    CHECK_FALSE(without([](auto& c) { c.cache_supported = false; }));
}

TEST_CASE("HUD repaint reasons: anything but the deadline repaints at once, in a fixed order") {
    app::HudPaintInputs in;
    in.cache_valid = true;
    in.framebuffer_width = in.swapchain_width = 1600;
    in.framebuffer_height = in.swapchain_height = 1000;
    CHECK(app::hud_paint_reason(in) == HudPaintReason::Deadline);

    auto with = [&](auto change) {
        app::HudPaintInputs c = in;
        change(c);
        return app::hud_paint_reason(c);
    };
    CHECK(with([](auto& c) { c.cache_valid = false; }) == HudPaintReason::Cache);
    CHECK(with([](auto& c) { c.refresh_unsubmitted = true; }) == HudPaintReason::Cache);
    CHECK(with([](auto& c) { c.refresh_pending = true; }) == HudPaintReason::Window);
    CHECK(with([](auto& c) { c.framebuffer_width = 1280; }) == HudPaintReason::Window);
    CHECK(with([](auto& c) { c.framebuffer_height = 720; }) == HudPaintReason::Window);
    CHECK(with([](auto& c) { c.dragging = true; }) == HudPaintReason::Cursor);
    CHECK(with([](auto& c) { c.close_top_window = true; }) == HudPaintReason::GameRequest);
    CHECK(with([](auto& c) { c.input = true; }) == HudPaintReason::Input);
    // The first reason wins: a lost cache over a resize over a drag over input.
    CHECK(with([](auto& c) {
              c.cache_valid = false;
              c.refresh_pending = true;
              c.dragging = true;
              c.input = true;
          }) == HudPaintReason::Cache);
    CHECK(with([](auto& c) {
              c.refresh_pending = true;
              c.dragging = true;
          }) == HudPaintReason::Window);
    CHECK(with([](auto& c) {
              c.dragging = true;
              c.close_top_window = true;
              c.input = true;
          }) == HudPaintReason::Cursor);
}

namespace {

// One ImGui frame with a window at (100, 100)-(400, 300), as the HUD paints it.
struct HudContext {
    HudContext() {
        ctx = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.DisplaySize = ImVec2(1280, 800);
        io.DeltaTime = 1.0f / 30.0f;
    }
    ~HudContext() { ImGui::DestroyContext(ctx); }
    HudContext(const HudContext&) = delete;
    HudContext& operator=(const HudContext&) = delete;
    void paint() {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(100, 100));
        ImGui::SetNextWindowSize(ImVec2(300, 200));
        ImGui::Begin("Window", nullptr, ImGuiWindowFlags_NoSavedSettings);
        ImGui::TextUnformatted("text");
        ImGui::End();
        if (second) { // (600, 100)-(800, 300)
            ImGui::SetNextWindowPos(ImVec2(600, 100));
            ImGui::SetNextWindowSize(ImVec2(200, 200));
            ImGui::Begin("Second", nullptr, ImGuiWindowFlags_NoSavedSettings);
            ImGui::TextUnformatted("text");
            ImGui::End();
        }
        ImGui::Render();
    }
    bool second = false;
    ImGuiContext* ctx = nullptr;
};

} // namespace

TEST_CASE("HUD repaint input: queued events between repaints") {
    HudContext hud;
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(600, 600);
    hud.paint();
    hud.paint();
    CHECK_FALSE(ui::detail::queued_input_needs_refresh(false)); // nothing queued

    // The mouse moving over the open world: the scene's, not the HUD's.
    io.AddMousePosEvent(700, 500);
    CHECK_FALSE(ui::detail::queued_input_needs_refresh(false));
    hud.paint();

    // Over the window: hover and tooltips need a repaint.
    io.AddMousePosEvent(200, 200);
    CHECK(ui::detail::queued_input_needs_refresh(false));
    // Not while mouse look turns the camera.
    CHECK_FALSE(ui::detail::queued_input_needs_refresh(true));
    hud.paint();
    hud.paint();

    // Leaving the hovered window repaints too (the UI still holds the mouse).
    io.AddMousePosEvent(700, 500);
    CHECK(ui::detail::queued_input_needs_refresh(false));
    hud.paint();
    hud.paint();

    // Any other event repaints, wherever the mouse is: a key, text, a click, the wheel.
    io.AddKeyEvent(ImGuiKey_A, true);
    CHECK(ui::detail::queued_input_needs_refresh(false));
    CHECK(ui::detail::queued_input_needs_refresh(true));
    hud.paint();
    io.AddKeyEvent(ImGuiKey_A, false);
    hud.paint();
    io.AddInputCharacter('a');
    CHECK(ui::detail::queued_input_needs_refresh(false));
    hud.paint();
    io.AddMouseButtonEvent(0, true);
    CHECK(ui::detail::queued_input_needs_refresh(false));
    hud.paint();
    io.AddMouseButtonEvent(0, false);
    hud.paint();
    io.AddMouseWheelEvent(0.0f, 1.0f);
    CHECK(ui::detail::queued_input_needs_refresh(false));
    hud.paint();
}

namespace {

struct TestPart {
    int pass = 0; // 0 opaque, 1 blended, 2 additive
};

struct TestChunk {
    glm::vec3 box_min{0.0f}, box_max{0.0f};
};

} // namespace

TEST_CASE("Actor parts per pass: boundaries, and a faded actor's opaque parts in the blended pass") {
    using render::ActorRenderer;
    // Sorted by pass: three opaque, two blended, one additive.
    const std::vector<TestPart> parts{{0}, {0}, {0}, {1}, {1}, {2}};
    const auto offsets = ActorRenderer::pass_offsets_of(parts);
    CHECK(offsets == std::array<std::size_t, 4>{0, 3, 5, 6});

    using Range = std::pair<std::size_t, std::size_t>;
    CHECK(ActorRenderer::pass_part_range(offsets, 0, false) == Range{0, 3});
    CHECK(ActorRenderer::pass_part_range(offsets, 1, false) == Range{3, 5});
    CHECK(ActorRenderer::pass_part_range(offsets, 2, false) == Range{5, 6});
    // Faded: nothing opaque, the opaque parts first in the blended pass, the additive ones unchanged; every part
    // still drawn once.
    CHECK(ActorRenderer::pass_part_range(offsets, 0, true) == Range{0, 0});
    CHECK(ActorRenderer::pass_part_range(offsets, 1, true) == Range{0, 5});
    CHECK(ActorRenderer::pass_part_range(offsets, 2, true) == Range{5, 6});

    // A pass with no parts is empty; no parts at all, every pass empty.
    const std::vector<TestPart> no_blended{{0}, {2}};
    const auto o2 = ActorRenderer::pass_offsets_of(no_blended);
    CHECK(o2 == std::array<std::size_t, 4>{0, 1, 1, 2});
    CHECK(ActorRenderer::pass_part_range(o2, 1, false) == Range{1, 1});
    const auto none = ActorRenderer::pass_offsets_of(std::vector<TestPart>{});
    for (int pass = 0; pass < 3; ++pass)
        for (bool faded : {false, true}) {
            const auto [first, end] = ActorRenderer::pass_part_range(none, pass, faded);
            CHECK(first == end);
        }
}

TEST_CASE("Water in view: a water draw needs its box and one chunk in the frustum, distant ones only when shown") {
    using render::ZoneRenderer;
    // The identity's clip volume: -1..1 across, 0..1 deep.
    const render::Frustum frustum = render::frustum_from(glm::mat4(1.0f));
    const render::Box inside{{-0.5f, -0.5f, 0.2f}, {0.5f, 0.5f, 0.8f}};
    const render::Box outside{{3.0f, 3.0f, 0.2f}, {4.0f, 4.0f, 0.8f}};
    const std::vector<TestChunk> seen_chunk{{{-0.2f, -0.2f, 0.4f}, {0.2f, 0.2f, 0.6f}}};
    const std::vector<TestChunk> hidden_chunks{{{2.0f, 2.0f, 0.4f}, {2.5f, 2.5f, 0.6f}},
                                               {{-0.2f, -0.2f, -3.0f}, {0.2f, 0.2f, -2.0f}}};
    std::vector<TestChunk> mixed = hidden_chunks;
    mixed.push_back(seen_chunk.front());

    CHECK(ZoneRenderer::water_draw_seen(frustum, false, false, inside, seen_chunk));
    CHECK(ZoneRenderer::water_draw_seen(frustum, false, false, inside, mixed));
    // The draw's box in view but none of its chunks: no copy needed.
    CHECK_FALSE(ZoneRenderer::water_draw_seen(frustum, false, false, inside, hidden_chunks));
    CHECK_FALSE(ZoneRenderer::water_draw_seen(frustum, false, false, inside, std::vector<TestChunk>{}));
    // The draw's box out of view: its chunks are not looked at.
    CHECK_FALSE(ZoneRenderer::water_draw_seen(frustum, false, false, outside, seen_chunk));
    // Distant water (the land round the zone) counts only while the distant land shows.
    CHECK_FALSE(ZoneRenderer::water_draw_seen(frustum, false, true, inside, seen_chunk));
    CHECK(ZoneRenderer::water_draw_seen(frustum, true, true, inside, seen_chunk));
    CHECK(ZoneRenderer::water_draw_seen(frustum, true, false, inside, seen_chunk));
}

TEST_CASE("HUD repaint input: a window opened or closed on the last repaint counts at once") {
    HudContext hud;
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(1000, 600);
    hud.paint();
    hud.paint();

    // Opened on the last repaint: a move over it repaints (ImGui's own hover test would wait a frame).
    hud.second = true;
    hud.paint();
    io.AddMousePosEvent(700, 200);
    CHECK(ui::detail::queued_input_needs_refresh(false));
    hud.paint();
    // Moved off it again, the UI let go of the mouse.
    io.AddMousePosEvent(1000, 600);
    hud.paint();
    hud.paint();

    // Closed on the last repaint: a move where it was is the scene's.
    hud.second = false;
    hud.paint();
    io.AddMousePosEvent(700, 200);
    CHECK_FALSE(ui::detail::queued_input_needs_refresh(false));
}
