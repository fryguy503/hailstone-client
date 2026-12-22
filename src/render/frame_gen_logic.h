#pragma once

// The decisions of frame generation (docs/graphics.md "Frame generation"), apart from the GPU work
// (render/frame_gen.h) so they can be tested: when a generated frame can be made, how many swapchain images it needs
// and how it is presented.

#include <cstdint>
#include <numbers>

namespace hailstone::render {

// The in-between frame's place in time: halfway from the last real frame (0) to this one (1).
inline constexpr float kFrameGenTime = 0.5f;

// What a frame knows when it decides whether to generate the frame before it.
struct FrameGenState {
    bool enabled = false;       // display.frame_gen, with a temporal upscaler (the motion comes from it)
    bool temporal_frame = false; // this frame ran the temporal upscaler (its motion and depth are this frame's)
    bool history_kept = false;  // and its history went on from the last frame's (no cut, no reset, no resize)
    bool previous_ready = false; // the last frame left its picture without the UI, at this frame's size
    bool camera_steady = true;   // the camera moved no more than kFrameGenMaxStep and turned no more than
                                 // kFrameGenMaxTurn since the last frame
};

// The camera's step between two frames past which no frame is made between them: running, even fast, moves it a
// unit or two a frame; the chase camera pushed in by a tree, or zoomed, snaps tens of units, and a frame half way
// through a snap uncovers half the scene at once (a second character beside the first). The history goes on.
inline constexpr float kFrameGenMaxStep = 8.0f;

// The camera's turn between two frames past which no frame is made between them: 12 degrees a frame, well above the
// fastest ordinary turn (about 5 degrees) so fast pans still generate, and a backstop for extreme spins where holes
// and edges are worse than showing the real frame twice. The history goes on.
inline constexpr float kFrameGenMaxTurn = 12.0f * std::numbers::pi_v<float> / 180.0f;

// A generated frame is made only between two real frames in a row of the same scene: the motion it follows is this
// frame's against the last one's, and a cut has none worth following (kettle-framegen shows the nearer real frame
// there; here the real frame is simply presented alone).
constexpr bool frame_gen_ready(const FrameGenState& s) {
    return s.enabled && s.temporal_frame && s.history_kept && s.previous_ready && s.camera_steady;
}

// Where none is made, the real frame is shown twice (as kettle-framegen shows the nearer real frame): presented
// alone it would break the pace of two images a frame, a hitch on top of the cut.
constexpr bool frame_gen_repeat(const FrameGenState& s) { return s.enabled && !frame_gen_ready(s); }

// A loop with no submission leaves all fields clear. Each image counts only when the presentation queue
// accepted it, independently of the other image. This cannot tell which pixels reached the display.
struct FrameOutcome {
    bool submitted = false;
    bool presented = false; // the real frame
    bool generated = false; // the extra image is an in-between frame
    bool repeated = false;  // the extra image is another copy of the real frame

    constexpr unsigned images() const {
        return static_cast<unsigned>(presented) + static_cast<unsigned>(generated || repeated);
    }
};

// What frame generation has done, for the performance window (VkContext::frame_gen_stats).
struct FrameGenStats {
    bool requested = false; // display.frame_gen asks for it
    bool active = false;    // it runs (a temporal upscaler, its images made)
    bool no_motion = false; // asked for under FSR 1, which has no motion to follow: off
    std::uint64_t real = 0;      // real frames presented while it ran
    std::uint64_t generated = 0; // in-between frames presented
    std::uint64_t skipped_cut = 0;      // repeat images presented at cuts, camera snaps or the first frame
    std::uint64_t skipped_no_image = 0; // ready, but no second swapchain image was free (or it was out of date)
    float pacing_wait_ms = 0.0f;        // the last frame's wait for its second image (the vsync pacing)
    float gpu_ms = -1.0f;    // the GPU time of the last measured frame with an in-between frame; < 0 not known
    float gpu_real_ms = -1.0f; // the same for a real frame alone (its composite)
    std::uint32_t images = 0, min_images = 0; // the swapchain's
    bool waits = false;      // frame_gen_fits: the second image is waited for (paced), else taken only when free
    const char* present_mode = "";
};

// The images asked for on a headless surface (VK_EXT_headless_surface: SDL's offscreen driver, every headless run and
// bench). Mesa's headless swapchain skips an image once after its present, so with N images it hands back the image
// presented one frame earlier once every 2^N - 1 frames, and that frame waits for the one before it on the GPU: with 5
// images 3.2 % of frames take a whole extra GPU frame. 12 images make it once in 4095 frames, past any --bench run.
inline constexpr std::uint32_t kHeadlessSwapchainImages = 12;

// The swapchain's image count for a surface's limits (`max_count` 0: none): one more than the minimum, as before, and
// one more again with frame generation, which holds two images per real frame (the generated one and the real one).
// With min + 2 images an application may wait without a timeout for its second (the Vulkan rule: at most
// count - minImageCount images held at once). A headless surface gets at least kHeadlessSwapchainImages; a window's
// surface keeps the count above.
constexpr std::uint32_t swapchain_image_count(std::uint32_t min_count, std::uint32_t max_count, bool frame_gen,
                                              bool headless = false) {
    std::uint32_t n = min_count + 1 + (frame_gen ? 1u : 0u);
    if (headless && n < kHeadlessSwapchainImages) n = kHeadlessSwapchainImages;
    if (max_count != 0 && n > max_count) n = max_count;
    return n;
}

// Frame generation can wait for its second image without a timeout only when the swapchain holds enough of them.
constexpr bool frame_gen_fits(std::uint32_t image_count, std::uint32_t min_count) {
    return image_count >= min_count + 2;
}

} // namespace hailstone::render
