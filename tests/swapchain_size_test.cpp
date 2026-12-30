// render/swapchain_size.h: when the swapchain is made again for a new size.

#include <doctest/doctest.h>

#include <array>

#include "render/swapchain_lifecycle.h"
#include "render/swapchain_size.h"
#include "render/vk_util.h"

using namespace hailstone::render;

TEST_CASE("Window projection follows the active rectangle while a HiDPI resize settles") {
    SceneResizeDebounce pending;
    Extent current{2560, 1440}, requested{1600, 900};
    for (unsigned frame = 1; frame <= 4; ++frame) {
        if (pending.update(requested, current)) current = requested;
        const bool fullscreen = current.width == 2560;
        auto area = window_view({1280, 720}, {2560, 1440}, fullscreen ? 0 : 480, fullscreen ? 0 : 240, current);
        CHECK(area.contains(200, 200) == (frame < 4));
        CHECK(area.contains(640, 360));
        CHECK(area.w == (frame < 4 ? 1280.0f : 800.0f));
    }
    CHECK_FALSE(window_view({1280, 720}, {}, 0, 0, current).contains(0, 0));
}

TEST_CASE("Continuous render scale edits result in one rebuild and presets cancel the wait") {
    RenderScaleEdit edit;
    for (int percent = 100; percent >= 33; --percent) {
        edit.changed();
        CHECK_FALSE(edit.due());
    }
    CHECK_FALSE(edit.due());
    CHECK_FALSE(edit.due());
    CHECK(edit.due());
    CHECK_FALSE(edit.due());
    edit.changed();
    edit.cancel();
    CHECK_FALSE(edit.pending());
}

TEST_CASE("Swapchain fences cover rejected presentations but never unsubmitted work") {
    CHECK(presentation_enqueued(VK_SUCCESS));
    CHECK(presentation_enqueued(VK_SUBOPTIMAL_KHR));
    CHECK(presentation_enqueued(VK_ERROR_OUT_OF_DATE_KHR));
    CHECK(presentation_enqueued(VK_ERROR_SURFACE_LOST_KHR));
    CHECK_FALSE(presentation_enqueued(VK_ERROR_OUT_OF_HOST_MEMORY));
    CHECK_FALSE(presentation_enqueued(VK_ERROR_OUT_OF_DEVICE_MEMORY));
    CHECK_FALSE(presentation_enqueued(VK_ERROR_DEVICE_LOST));
}

TEST_CASE("Only an OUT_OF_DATE presentation fence may stall and skip retirement") {
    CHECK(presentation_fence_may_stall(VK_ERROR_OUT_OF_DATE_KHR));
    CHECK_FALSE(presentation_fence_may_stall(VK_SUCCESS));
    CHECK_FALSE(presentation_fence_may_stall(VK_SUBOPTIMAL_KHR));
    CHECK_FALSE(presentation_fence_may_stall(VK_ERROR_SURFACE_LOST_KHR));
    CHECK_FALSE(presentation_fence_may_stall(VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT));
    CHECK_FALSE(presentation_fence_may_stall(VK_ERROR_OUT_OF_HOST_MEMORY));
    CHECK_FALSE(presentation_fence_may_stall(VK_ERROR_OUT_OF_DEVICE_MEMORY));
    CHECK_FALSE(presentation_fence_may_stall(VK_ERROR_DEVICE_LOST));
    CHECK(presentation_fence_blocks_retirement(true, false));
    CHECK_FALSE(presentation_fence_blocks_retirement(true, true));
    CHECK_FALSE(presentation_fence_blocks_retirement(false, false));
    CHECK_FALSE(presentation_fence_blocks_retirement(false, true));
}

TEST_CASE("A timed-out presentation fence reuse takes a fresh fence; errors are not a replacement") {
    CHECK(presentation_fence_needs_replacement(VK_TIMEOUT));
    CHECK_FALSE(presentation_fence_needs_replacement(VK_SUCCESS));
    CHECK_FALSE(presentation_fence_needs_replacement(VK_ERROR_DEVICE_LOST));
    CHECK_FALSE(presentation_fence_needs_replacement(VK_ERROR_OUT_OF_DATE_KHR));
    CHECK_FALSE(presentation_fence_needs_replacement(VK_ERROR_OUT_OF_HOST_MEMORY));
}

TEST_CASE("Swapchain size: a surface that lags a resize is caught up; one that differs for good is not chased") {
    const Extent old_size{800, 600}, new_size{1024, 768};
    // The window changed: made again.
    CHECK(swapchain_outdated(new_size, old_size, std::nullopt, old_size));
    // Made for 1024x768 while the surface still said 800x600: the surface is watched.
    CHECK(surface_watch_frames(old_size, new_size) == kSurfaceWatchFrames);
    CHECK_FALSE(swapchain_outdated(new_size, new_size, old_size, old_size)); // still lagging
    CHECK(swapchain_outdated(new_size, new_size, new_size, old_size));       // caught up: made again
    // Made again at the surface's new size, which is the window's: nothing more to watch.
    CHECK(surface_watch_frames(new_size, new_size) == 0);
    // A surface left to the swapchain (no currentExtent): nothing to watch.
    CHECK(surface_watch_frames(std::nullopt, new_size) == 0);
    // A surface that keeps another size for good: once made at it, the comparison with the swapchain's own extent
    // stays equal, so it is not made again every frame (and the watch runs out).
    const Extent scaled{2048, 1536};
    CHECK(surface_watch_frames(scaled, new_size) == kSurfaceWatchFrames);
    CHECK_FALSE(swapchain_outdated(new_size, new_size, scaled, scaled));
    CHECK_FALSE(swapchain_outdated(new_size, new_size, std::nullopt, scaled));
}

TEST_CASE("Swapchain size: a minimised surface (a zero side) waits; an undefined extent does not") {
    CHECK(surface_extent_empty(Extent{0, 0}));   // Windows, minimised
    CHECK(surface_extent_empty(Extent{0, 600}));
    CHECK(surface_extent_empty(Extent{800, 0}));
    CHECK_FALSE(surface_extent_empty(Extent{800, 600}));
    CHECK_FALSE(surface_extent_empty(Extent{1, 1}));
    // The size left to the swapchain (Wayland, say): the window's size is taken instead.
    CHECK_FALSE(surface_extent_empty(Extent{kSurfaceExtentUndefined, kSurfaceExtentUndefined}));
}

TEST_CASE("Scene rect: a dragged size waits until it settles; a held one is made once") {
    SceneResizeDebounce d;
    const Extent made{800, 600};
    CHECK_FALSE(d.update(made, made));
    // A drag: a new size every frame never settles, until the longest wait runs out.
    std::uint32_t frames = 0;
    bool rebuilt = false;
    for (std::uint32_t w = 801; !rebuilt && w < 900; ++w) {
        ++frames;
        rebuilt = d.update(Extent{w, 600}, made);
    }
    CHECK(rebuilt);
    CHECK(frames == kSceneRectMaxWaitFrames);
    // A size that holds: made again after kSceneRectSettleFrames.
    const Extent next{1000, 600};
    for (std::uint32_t i = 1; i < kSceneRectSettleFrames; ++i) CHECK_FALSE(d.update(next, made));
    CHECK(d.update(next, made));
    // Back at the targets' size: nothing to make, and the wait starts afresh.
    CHECK_FALSE(d.update(next, next));
    CHECK_FALSE(d.update(Extent{1001, 600}, next));
    CHECK_FALSE(d.update(next, next));
}

TEST_CASE("Swapchain retirement requires a completed acquire of an already presented replacement image") {
    PresentationProgress progress;
    progress.begin_chain(4);
    progress.on_submit(1, 1, std::nullopt);
    progress.on_present(1);
    progress.on_submit(2, 2, std::nullopt);
    progress.on_present(2);
    CHECK_FALSE(progress.completed(2));
    progress.on_submit(3, 3, 1); // generated image waited on this chain's earlier present
    CHECK_FALSE(progress.completed(2));
    CHECK(progress.completed(3));

    // Replacements in quick succession do not inherit any proof from an older chain.
    progress.begin_chain(3);
    progress.on_submit(4, 1, std::nullopt);
    CHECK_FALSE(progress.completed(4));
    progress.on_present(1);
    progress.on_submit(5, 1, std::nullopt);
    CHECK_FALSE(progress.completed(4));
    CHECK(progress.completed(5));
    progress.begin_chain(0); // failed creation before another attempt
    CHECK_FALSE(progress.completed(5));
}

TEST_CASE("Swapchain replacements under pressure wait for a stable request and keep the old presentation proof") {
    ReplacementGate gate;
    PresentationProgress proof;
    std::size_t retired = 0;
    for (unsigned i = 0; i < 300; ++i) {
        ReplacementGate::Request request{{640 + i % 2, 480}, {640, 480}, static_cast<int>(i % 2), false};
        if (!gate.ready(retired, request)) continue;
        ++retired;
        proof.begin_chain(3);
        proof.on_submit(i + 1, 0, std::nullopt);
        proof.on_present(0);
    }
    CHECK(retired == ReplacementGate::pressure);
    CHECK_FALSE(proof.completed(300));
    ReplacementGate::Request final{{800, 600}, {800, 600}, 0, false};
    for (int i = 0; i < 3; ++i) CHECK_FALSE(gate.ready(retired, final));
    CHECK(gate.ready(retired, final));
    proof.begin_chain(3);
    proof.on_present(1);
    proof.on_submit(302, 1, std::nullopt);
    CHECK_FALSE(proof.completed(301));
    CHECK(proof.completed(302));
    CHECK(gate.ready(0, final));
}

TEST_CASE("Swapchain suboptimal hints from acquire and both presents trigger one rebuild until a clean frame") {
    SuboptimalSurface surface;
    CHECK(surface.observe());
    CHECK_FALSE(surface.observe());
    surface.frame_finished();
    for (int i = 0; i < 10; ++i) {
        CHECK_FALSE(surface.observe());
        surface.frame_finished();
    }
    surface.frame_finished();
    CHECK(surface.observe());
}

TEST_CASE("Swapchain queries discard partial results and handle failure before consuming the count") {
    int calls = 0;
    auto query = [&](std::uint32_t* count, int* values) {
        ++calls;
        if (!values) {
            *count = calls == 1 ? 1u : 2u;
            return VK_SUCCESS;
        }
        values[0] = 1;
        if (*count == 1) return VK_INCOMPLETE;
        values[1] = 2;
        return VK_SUCCESS;
    };
    const auto entries = surface_entries<int>(query, "test query");
    REQUIRE(entries.size() == 2);
    CHECK(entries[1] == 2);
    CHECK(calls == 4);
    auto empty = [](std::uint32_t* count, int*) {
        *count = 0;
        return VK_SUCCESS;
    };
    CHECK(enumerate_vk<int>(empty, "extensions").empty());
    CHECK_THROWS_AS(surface_entries<int>(empty, "formats"), SurfaceChanged);
    auto missing = [](std::uint32_t* count, int*) {
        *count = UINT32_MAX;
        return VK_ERROR_SURFACE_LOST_KHR;
    };
    CHECK_THROWS_AS(surface_entries<int>(missing, "test surface"), SurfaceChanged);
    CHECK_THROWS_AS(check_surface(VK_ERROR_DEVICE_LOST, "test device"), DeviceLost);
    calls = 0;
    auto volatile_list = [&](std::uint32_t*, int*) {
        ++calls;
        return VK_INCOMPLETE;
    };
    CHECK_THROWS_AS(surface_entries<int>(volatile_list, "test volatile"), SurfaceChanged);
    CHECK(calls == 4);
}

TEST_CASE("Swapchain creation waits for a drawable framebuffer and uses a supported alpha mode") {
    VkSurfaceCapabilitiesKHR caps{};
    caps.currentExtent = {UINT32_MAX, UINT32_MAX};
    caps.maxImageExtent = {4096, 4096};
    CHECK_FALSE(surface_paused(caps, {640, 480}));
    CHECK(surface_paused(caps, {0, 0}));
    caps.maxImageExtent = {0, 0};
    CHECK(surface_paused(caps, {640, 480}));
    caps.currentExtent = {0, 480};
    caps.maxImageExtent = {4096, 4096};
    CHECK(surface_paused(caps, {640, 480}));
    CHECK(surface_alpha(VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) == VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR);
    CHECK(surface_alpha(VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR | VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) ==
          VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
    CHECK_THROWS_AS(surface_alpha(0), SurfaceChanged);
}

TEST_CASE("Swapchain format changes require a new renderer, a reordered list preserves compatible pipelines") {
    const VkSurfaceFormatKHR rgba{VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    const VkSurfaceFormatKHR bgra{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    const std::array both{rgba, bgra};
    const std::array changed{rgba};
    CHECK(surface_format(both, VK_FORMAT_UNDEFINED).format == rgba.format);
    CHECK(surface_format(both, bgra.format).format == bgra.format);
    CHECK_THROWS_AS(surface_format(changed, bgra.format), SurfaceChanged);
    CHECK_THROWS_AS(surface_format({}, VK_FORMAT_UNDEFINED), SurfaceChanged);
}

TEST_CASE("Screenshots: only 8-bit RGBA and BGRA swapchains are read back") {
    CHECK(screenshot_format_supported(VK_FORMAT_B8G8R8A8_UNORM));
    CHECK(screenshot_format_supported(VK_FORMAT_R8G8B8A8_SRGB));
    CHECK_FALSE(screenshot_format_supported(VK_FORMAT_R16G16B16A16_SFLOAT));
    CHECK_FALSE(screenshot_format_supported(VK_FORMAT_A2B10G10R10_UNORM_PACK32));
}
