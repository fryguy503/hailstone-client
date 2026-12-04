// ui::imgui_frame (ui/imgui_frame.h): ImGui's int frame count widened to 64 bits, right across its wrap past
// INT_MAX and across a new context, standing still without one.
#include <doctest/doctest.h>

#include <climits>
#include <cstdint>

#include <imgui.h>
#include <imgui_internal.h>

#include "ui/imgui_frame.h"
#include "ui/refresh_schedule.h"

using hailstone::ui::imgui_frame;

TEST_CASE("imgui_frame: follows ImGui's frames, across its int wrap and a new context") {
    ImGuiContext* ctx = ImGui::CreateContext();
    const std::uint64_t start = imgui_frame(); // a new context: one past whatever came before
    CHECK(imgui_frame() == start);             // no frame since: the same
    GImGui->FrameCount += 1;
    CHECK(imgui_frame() == start + 1);
    GImGui->FrameCount += 5; // frames not asked about are counted all the same
    CHECK(imgui_frame() == start + 6);
    // The count going back to 0 (a context made again, maybe at the same address): one on, not 2^32 - 6.
    GImGui->FrameCount = 0;
    CHECK(imgui_frame() == start + 7);
    // ImGui's count reaching INT_MAX and going on (its own increment wraps to INT_MIN): one frame each, upwards.
    GImGui->FrameCount = INT_MAX - 1;
    const std::uint64_t before_wrap = imgui_frame();
    CHECK(before_wrap > start + 7);
    GImGui->FrameCount = INT_MAX;
    CHECK(imgui_frame() == before_wrap + 1);
    GImGui->FrameCount = INT_MIN; // (what the wrapped increment gives)
    CHECK(imgui_frame() == before_wrap + 2);
    GImGui->FrameCount = INT_MIN + 1;
    CHECK(imgui_frame() == before_wrap + 3);
    ImGui::DestroyContext(ctx);
    // No context: it stands where it was.
    CHECK(imgui_frame() == before_wrap + 3);
}

TEST_CASE("UI refresh scheduler: 30 Hz independently of present cadence") {
    using namespace std::chrono_literals;
    hailstone::ui::RefreshSchedule schedule;
    const auto start = hailstone::ui::RefreshSchedule::Clock::time_point{};
    int paints = 0;
    for (int i = 0; i < 300; ++i) {
        // All the simulated ticks below are part of the 3D scene's first second.
        const auto display_now = start + (1000000000ns * i) / 300;
        if (schedule.due(display_now, 30, false)) {
            ++paints;
            schedule.painted(display_now, 30);
        }
    }
    CHECK(paints == 30);
}

TEST_CASE("UI refresh scheduler: urgent interaction, live rate changes and uncapped mode") {
    using namespace std::chrono_literals;
    hailstone::ui::RefreshSchedule schedule;
    const auto start = hailstone::ui::RefreshSchedule::Clock::time_point{};
    REQUIRE(schedule.due(start, 30, false));
    schedule.painted(start, 30);
    CHECK_FALSE(schedule.due(start + 5ms, 30, false));
    CHECK(schedule.due(start + 5ms, 30, true));
    schedule.painted(start + 5ms, 30);
    CHECK_FALSE(schedule.due(start + 35ms, 30, false));
    CHECK(schedule.due(start + 39ms, 30, false));
    CHECK(schedule.due(start + 6ms, 120, false));
    CHECK(schedule.due(start + 6ms, 0, false));
    schedule.reset();
    CHECK(schedule.due(start + 7ms, 30, false));
}
