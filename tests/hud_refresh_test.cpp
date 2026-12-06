// The paced HUD's decisions (app/hud_refresh.h, ui::detail::queued_input_needs_refresh) and the idle scene work it
// came with: the water draws that make the opaque colour copy needed (ZoneRenderer::water_draw_seen) and an actor's
// parts per pass (ActorRenderer::pass_offsets_of, pass_part_range).
#include <doctest/doctest.h>

#include <string_view>
#include <vector>

#include <glm/glm.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include "app/hud_refresh.h"
#include "app/ui_refresh_option.h"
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
    CHECK(with([](auto& c) { c.input = c.quiet_input = true; }) == HudPaintReason::QuietInput);
    CHECK(with([](auto& c) { c.input = c.key_input = true; }) == HudPaintReason::KeyInput);
    CHECK(with([](auto& c) { c.replay_stale = true; }) == HudPaintReason::Cache); // a kept window's glyphs moved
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

TEST_CASE("HUD routine refreshes: skipped while nothing changed, never for more than a second") {
    using namespace std::chrono_literals;
    CHECK(app::hud_deadline_paints(true, 0ms));
    CHECK_FALSE(app::hud_deadline_paints(false, 0ms));
    CHECK_FALSE(app::hud_deadline_paints(false, 999ms));
    CHECK(app::hud_deadline_paints(false, app::kMaxHudIdle));
}

TEST_CASE("HUD refresh meter: the last whole seconds' rates, per second and per paint") {
    using namespace std::chrono_literals;
    using Clock = app::HudRefreshMeter::Clock;
    app::HudRefreshMeter meter;
    const auto t0 = Clock::time_point{} + 100s;
    CHECK(meter.rates(t0).seconds == 0.0f);
    CHECK(app::hud_rates_text(meter.rates(t0)).front() == "no HUD frames counted yet");
    // Two whole seconds of 10 frames: 4 painted (2 routine with 3 Lua windows drawn and 7 kept, 1 input, 1 routine
    // for other windows), 6 routine refreshes skipped with the cached HUD shown.
    for (int s = 0; s < 2; ++s)
        for (int f = 0; f < 10; ++f) {
            app::HudFrameSample x;
            x.painted = f < 4;
            x.reused = !x.painted;
            x.reason = f == 2 ? HudPaintReason::Input : HudPaintReason::Deadline;
            x.routine = f != 2;
            x.cause = f < 2 ? app::HudRoutineCause::LuaWindows
                    : f == 3 ? app::HudRoutineCause::OtherWindows : app::HudRoutineCause::Skipped;
            if (x.painted) x.lua_drawn = 3, x.lua_kept = 7, x.other_drawn = 1;
            meter.add(x, t0 + std::chrono::seconds(s) + std::chrono::milliseconds(f * 90));
        }
    const auto r = meter.rates(t0 + 2s + 10ms); // (the running second does not count)
    CHECK(r.seconds == 2.0f);
    CHECK(r.frames == doctest::Approx(10.0f));
    CHECK(r.paints == doctest::Approx(4.0f));
    CHECK(r.reused == doctest::Approx(6.0f));
    CHECK(r.routine == doctest::Approx(9.0f));
    CHECK(r.by_cause[static_cast<std::size_t>(app::HudRoutineCause::Skipped)] == doctest::Approx(6.0f));
    CHECK(r.by_cause[static_cast<std::size_t>(app::HudRoutineCause::LuaWindows)] == doctest::Approx(2.0f));
    CHECK(r.by_reason[static_cast<std::size_t>(HudPaintReason::Input)] == doctest::Approx(1.0f));
    CHECK(r.lua_drawn == doctest::Approx(3.0f));
    CHECK(r.lua_kept == doctest::Approx(7.0f));
    CHECK(r.other_drawn == doctest::Approx(1.0f));
    const auto text = app::hud_rates_text(r);
    REQUIRE(text.size() == 4);
    CHECK(text[1] == "routine refreshes 9.0/s, 6.0 skipped (67%); painted for a Lua window's inputs 2.0/s, "
                     "other windows 1.0/s");
    CHECK(text[2] == "other paints: input 1.0/s");
    CHECK(text[3] == "per paint: Lua windows 3.0 drawn, 7.0 kept (70% kept); other windows 1.0 drawn, 0.0 kept");
    // Seconds older than kSeconds drop out.
    CHECK(meter.rates(t0 + 10s).seconds == 0.0f);
}

TEST_CASE("HUD window tally: each other window's paints by name, including one missing from the last paint") {
    using namespace std::chrono_literals;
    using Clock = app::HudWindowTally::Clock;
    app::HudWindowTally tally;
    const auto t0 = Clock::time_point{} + 100s;
    CHECK(app::hud_window_tally_text(tally.totals(t0)).empty());
    // 10 paints: a plugin's window drawn on every one, a stock window on 3, a kept one on 6.
    for (int f = 0; f < 10; ++f) {
        const auto at = t0 + std::chrono::milliseconds(f * 90);
        tally.paint(at);
        tally.add("E3 PlayerInfo Hud", false, at);
        if (f % 3 == 0 && f < 9) tally.add("Player", false, at);
        if (f < 6) tally.add("E3 Party Hud", true, at);
    }
    const auto totals = tally.totals(t0 + 1s + 10ms);
    CHECK(totals.paints == 10);
    CHECK(totals.windows.at("Player").drawn == 3);
    CHECK(app::hud_window_tally_text(totals) ==
          "other windows over 10 paints: E3 Party Hud drawn 0, kept 6, E3 PlayerInfo Hud drawn 10, Player drawn 3");
    CHECK(tally.totals(t0 + 10s).paints == 0);
}

// A repaint that kept nothing (a click, a request) owes a follow-up: the next routine refresh paints, every window live,
// even with nothing changed, and stays owed until a repaint is made.
// ui.skip_unchanged_refreshes gates only whether a routine refresh may not paint at all: off (the default), every one
// paints, and it still keeps the windows whose inputs did not change.
TEST_CASE("HUD refresh: with skipping off every routine refresh paints, keeping windows") {
    using namespace std::chrono_literals;
    CHECK_FALSE(app::kDefaultSkipUnchangedRefreshes);
    CHECK(app::hud_routine_paints(false, false, 0ms));
    CHECK(app::hud_routine_paints(false, true, 0ms));
    CHECK_FALSE(app::hud_routine_paints(true, false, 0ms)); // on: nothing changed, skipped
    CHECK(app::hud_routine_paints(true, true, 0ms));
    CHECK(app::hud_routine_paints(true, false, app::kMaxHudIdle));
    CHECK(app::hud_replay_allowed(HudPaintReason::Deadline, HudPaintReason::Deadline)); // (either way)
    CHECK(std::string_view(app::kHudRoutineCauseNames[static_cast<std::size_t>(app::HudRoutineCause::NotSkipping)]) ==
          "skipping off");
}

TEST_CASE("HUD refresh: the follow-up to a repaint that kept nothing is owed until it paints") {
    for (auto keeps : {HudPaintReason::Deadline, HudPaintReason::QuietInput, HudPaintReason::KeyInput})
        CHECK_FALSE(app::hud_follow_up_due(keeps));
    CHECK_FALSE(app::hud_follow_up_due(HudPaintReason::FreeRunning)); // (not cached: every paint draws all anyway)
    for (auto other : {HudPaintReason::Cache, HudPaintReason::Window, HudPaintReason::Cursor, HudPaintReason::Input,
                       HudPaintReason::GameRequest}) {
        CHECK(app::hud_follow_up_due(other));
        CHECK_FALSE(app::hud_replay_allowed(HudPaintReason::Deadline, other)); // (and it draws every window)
        // Then it is no longer owed: the follow-up was a routine repaint.
        CHECK_FALSE(app::hud_follow_up_due(HudPaintReason::Deadline));
    }
    CHECK(std::string_view(app::kHudRoutineCauseNames[static_cast<std::size_t>(app::HudRoutineCause::FollowUp)]) ==
          "the follow-up to an input");
}

TEST_CASE("HUD kept windows: only on a routine or quiet input's refresh after one of those") {
    CHECK(app::hud_replay_allowed(HudPaintReason::Deadline, HudPaintReason::Deadline));
    // A mouse move or typing changes only the windows drawn again anyway (can_replay).
    CHECK(app::hud_replay_allowed(HudPaintReason::QuietInput, HudPaintReason::Deadline));
    CHECK(app::hud_replay_allowed(HudPaintReason::Deadline, HudPaintReason::QuietInput));
    CHECK(app::hud_replay_allowed(HudPaintReason::QuietInput, HudPaintReason::QuietInput));
    CHECK_FALSE(app::hud_replay_allowed(HudPaintReason::QuietInput, HudPaintReason::Input));
    // A key the game takes: the windows reading keys draw on it (LuaUi::set_paint_cache), the others are kept.
    CHECK(app::hud_replay_allowed(HudPaintReason::KeyInput, HudPaintReason::QuietInput));
    CHECK(app::hud_replay_allowed(HudPaintReason::Deadline, HudPaintReason::KeyInput));
    for (auto other : {HudPaintReason::FreeRunning, HudPaintReason::Cache, HudPaintReason::Window,
                       HudPaintReason::Cursor, HudPaintReason::Input, HudPaintReason::GameRequest}) {
        CHECK_FALSE(app::hud_replay_allowed(other, HudPaintReason::Deadline));
        CHECK_FALSE(app::hud_replay_allowed(HudPaintReason::Deadline, other)); // the repaint after an input's
    }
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

// With nothing queued, a held item repaints every frame (its window), and an idle text field does not: its caret
// blinks on the routine refreshes, which keep painting meanwhile (HudRoutineCause::TextField).
TEST_CASE("HUD repaint input: an idle text field waits for the routine refresh; a held item does not") {
    using ui::detail::InputRefresh;
    CHECK(ui::detail::idle_input_refresh(false, false) == InputRefresh::None);
    CHECK(ui::detail::idle_input_refresh(true, false) == InputRefresh::Quiet); // a drag, a slider
    CHECK(ui::detail::idle_input_refresh(true, true) == InputRefresh::None);   // a text field (it holds the item)
    CHECK(ui::detail::idle_input_refresh(false, true) == InputRefresh::None);
    CHECK(std::string_view(app::kHudRoutineCauseNames[static_cast<std::size_t>(app::HudRoutineCause::TextField)]) ==
          "a text field's caret");
}

TEST_CASE("HUD repaint input: a quiet input changes only the windows drawn again anyway") {
    using ui::detail::InputRefresh;
    HudContext hud;
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(700, 500);
    hud.paint();
    hud.paint();
    CHECK(ui::detail::queued_input_refresh(false) == InputRefresh::None);
    io.AddMousePosEvent(200, 200); // over the window: its hover
    CHECK(ui::detail::queued_input_refresh(false) == InputRefresh::Quiet);
    io.AddMouseButtonEvent(0, true); // a click: anything
    CHECK(ui::detail::queued_input_refresh(false) == InputRefresh::Full);
    hud.paint();
    io.AddMouseButtonEvent(0, false);
    hud.paint();
    io.AddKeyEvent(ImGuiKey_A, true); // a key the game takes (no field has the keyboard): the windows reading keys
    CHECK(ui::detail::queued_input_refresh(false) == InputRefresh::Keys);
    io.AddMouseWheelEvent(0.0f, 1.0f); // with the wheel: anything
    CHECK(ui::detail::queued_input_refresh(false) == InputRefresh::Full);
    hud.paint();
    io.AddKeyEvent(ImGuiKey_A, false);
    hud.paint();
    // The right button over the world (turning the camera): the windows that read that button.
    io.AddMousePosEvent(700, 500);
    hud.paint();
    hud.paint();
    ui::detail::InputReads reads;
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
    CHECK(ui::detail::queued_input_refresh(true, &reads) == InputRefresh::Keys);
    CHECK(reads.right);
    CHECK_FALSE(reads.left);
    CHECK_FALSE(reads.keys);
    hud.paint();
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
    CHECK(ui::detail::queued_input_refresh(true) == InputRefresh::Keys);
    hud.paint();
    // On a window, a click is anything.
    io.AddMousePosEvent(200, 200);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    CHECK(ui::detail::queued_input_refresh(false) == InputRefresh::Full);
    hud.paint();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    hud.paint();
    io.AddKeyEvent(ImGuiKey_A, true);
    hud.paint();
    io.AddKeyEvent(ImGuiKey_A, false);
    hud.paint();
    // Typing in a field: its window holds the active item. A modifier, Enter, Escape and Tab reach other windows.
    auto typing = [&](auto queue) {
        hud.paint();
        io.WantTextInput = true; // (as a text field with the keyboard left it on the last frame)
        queue();
        const InputRefresh r = ui::detail::queued_input_refresh(false);
        hud.paint();
        return r;
    };
    CHECK(typing([&] { io.AddInputCharacter('a'); }) == InputRefresh::Quiet);
    CHECK(typing([&] { io.AddKeyEvent(ImGuiKey_Backspace, true); }) == InputRefresh::Quiet);
    CHECK(typing([&] { io.AddKeyEvent(ImGuiKey_Backspace, false); }) == InputRefresh::Quiet);
    CHECK(typing([&] { io.AddKeyEvent(ImGuiMod_Shift, true); }) == InputRefresh::Full);
    CHECK(typing([&] { io.AddKeyEvent(ImGuiMod_Shift, false); }) == InputRefresh::Full);
    CHECK(typing([&] { io.AddKeyEvent(ImGuiKey_Enter, true); }) == InputRefresh::Full);
    CHECK(typing([&] { io.AddKeyEvent(ImGuiKey_Enter, false); }) == InputRefresh::Full);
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
    // Opaque parts that may fade on their own: the blended pass runs over them too, the others unchanged.
    CHECK(ActorRenderer::pass_part_range(offsets, 0, false, true) == Range{0, 3});
    CHECK(ActorRenderer::pass_part_range(offsets, 1, false, true) == Range{0, 5});
    CHECK(ActorRenderer::pass_part_range(offsets, 2, false, true) == Range{5, 6});
    // An opaque part fading is drawn in the blended pass, not the opaque one; one not fading the other way about.
    CHECK_FALSE(ActorRenderer::part_in_pass(0, true, false, true));
    CHECK(ActorRenderer::part_in_pass(1, true, false, true));
    CHECK(ActorRenderer::part_in_pass(0, true, false, false));
    CHECK_FALSE(ActorRenderer::part_in_pass(1, true, false, false));
    // Blended parts, and every part of a faded actor, stay in their range.
    CHECK(ActorRenderer::part_in_pass(1, false, false, false));
    CHECK(ActorRenderer::part_in_pass(1, true, true, false));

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
