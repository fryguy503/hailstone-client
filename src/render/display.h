#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "render/device_status.h"
#include "render/frame_gen_logic.h"
#include "render/frame_waits.h"
#include "render/gpu_timer.h"
#include "render/graphics_tier.h"
#include "render/renderer.h"
#include "render/renderer_choice.h"
#include "render/scene_options.h"
#include "render/stream_readback.h"

namespace hailstone::render {

class UpscalerProvider;
struct BuiltInUpscaler;
class SceneDevice;
struct FrameInfo;

// A frame is borrowed until submission. Scene backends supply a recording
// target, draw-stream backends take a list with an optional lighting pass.
struct FrameTarget {
    Extent size;
    FrameInfo* recording = nullptr;
    std::vector<rhi::Draw>* draws = nullptr;
    const rhi::Effects* effects = nullptr;
    const rhi::Rings* rings = nullptr; // the target rings (render/target_ring.h), borrowed until presented
    const rhi::Flora* flora = nullptr; // the flora (render/portable_flora.h), borrowed until presented
    const rhi::Actors* actors = nullptr; // the characters (render/portable_actors.h), borrowed until presented
    const rhi::Zone* zone = nullptr;     // the zone (render/zone_draw_plan.h), borrowed until presented
    const rhi::Objects* objects = nullptr; // the world's objects (render/object_plan.h), borrowed until presented
    const rhi::Particles* particles = nullptr; // the particle layers' streams (render/particle_build.h), borrowed
    rhi::Hud hud{}; // the HUD kept between repaints (ui::ImGuiLayer::render), with a module that caches it
    float clear[4]{0, 0, 0, 1};
};

// One device for the lifetime of the window. A restart preserves this object
// and the UI's device reference. A retained draw stream can replay uploads
// directly, other devices ask the client to repopulate the scene.
class Display {
public:
    Display(const RendererChoice& choice, platform::Window& window, bool validation,
            DeviceOptions options = {}, std::string_view provider = {});
    ~Display();

    Renderer* portable() const { return renderer_.get(); }
    bool retains_resources() const { return renderer_ != nullptr; }
    // Retained uploads can finish a zone load without a live GPU. The
    // client still waits for recovery before submitting the next frame.
    bool can_build_scene() const { return retains_resources() || !device_lost(); }
    template<class Create> decltype(auto) bind(Create&& create);
    template<class T, class... Args> std::unique_ptr<T> make(Args&&... args);
    template<class T, class... Args> std::unique_ptr<T> make_scene(Args&&... args);
    template<class T, class... Args> std::unique_ptr<T> make_resource(Args&&... args);

    bool device_lost() const;
    void note_device_lost(std::string_view reason);
    void simulate_device_lost();
    // /debug_framedump: VkContext::dump_next_frame, or Renderer::dump_next_frame with a module.
    void dump_next_frame(std::filesystem::path folder, std::vector<std::string> header);
    bool restart_requested() const;
    void request_renderer_restart(std::string_view reason);
    const std::string& device_lost_reason() const;
    void wait_idle();
    void release_device(DeviceOptions& options);
    void recreate(DeviceOptions options, std::string_view provider);
    void set_vsync(Vsync mode);
    // In live play a display with no free image can skip drawing. Captures and benchmarks keep drawing.
    void set_interactive_pacing(bool on);
    Vsync vsync() const;
    void set_scene_options(const SceneOptions& options, const std::filesystem::path& shaders);
    // Whether the modern lighting needs the sun's shadow map in the zone in play (render/sun_shadow_need.h); outside
    // a recorded frame. Nothing for a portable renderer, which keeps its own.
    void need_sun_shadow_map(bool needed);
    const SceneOptions& scene_options() const;
    const UpscalerProvider* upscaler_provider() const;
    const UpscalerProvider* active_upscaler_provider() const;
    // The upscalers the running renderer has of its own, beside the client's and the add-ons installed.
    std::vector<BuiltInUpscaler> built_in_upscalers() const;
    const std::string& gpu_description() const;
    bool validation() const { return validation_; }
    const std::string& gpu_name() const;
    GpuProfile gpu_profile() const;
    // The memory heaps' use and budget, and whether those come from the driver: Vulkan's (VMA's budgets) or a renderer
    // module's (rhi::Memory); none from a module that does not say.
    std::vector<HeapUse> heap_use() const;
    bool memory_budget() const;
    // heap_use with the renderer's named parts (MemoryReport), for the performance window and /debug_perfdump.
    MemoryReport memory_report() const;
    bool timestamp_capable() const;
    // Whether the scene is drawn for a GPU with tile memory (DeviceCaps::tile_memory).
    bool tile_memory() const;
    FrameGenStats frame_gen_stats() const;
    // How long the frames wait as they begin, and how the swapchain presents (empty: a module's own, not known here).
    FrameWaits frame_waits() const;
    std::string_view present_mode() const;
    std::span<const GpuSection> gpu_sections() const;
    std::uint64_t gpu_sections_serial() const;
    std::uint64_t frames_begun() const;
    Extent swapchain_extent() const;
    Extent scene_extent() const;
    std::uint32_t scene_samples() const;
    Extent swapchain_made_for() const;
    ViewRect active_scene_rect() const;
    void set_scene_rect(ViewRect rect);
    void set_zone_post_effects(const std::array<float, 6>& levels, std::uint32_t tint);
    void reset_history();
    bool hud_cache_supported() const;
    bool hud_cache_valid() const;
    bool hud_cache_refresh_pending() const;
    void invalidate_hud_cache();
    PresentStamp last_present() const;
    void screenshot_generated(bool on);
    bool request_screenshot(std::filesystem::path path, std::uint32_t max_width = 0,
                            ScreenshotMode mode = ScreenshotMode::File);
    // Once per acquired frame, before any overlay. Drain a completed world-only frame from the same epoch
    // even when skipping this capture. Epoch zero discards and frees each buffer on its next turn.
    // Fit within 720p or 1080p, or keep the native swapchain dimensions (0).
    bool stream_supported(int max_height = 720) const;
    bool stream_frame(const FrameTarget& target, bool capture, std::uint64_t epoch, const StreamConsumer& consume,
                      int max_height = 720);

    // Acquisition, recording and presentation form one transaction. No
    // drawing callback runs on a skipped frame.
    template<class Prepare, class Scene, class Overlay>
    std::optional<FrameOutcome> frame(bool due, bool timing, Prepare prepare, Scene scene, Overlay overlay) {
        auto target = due ? acquire(timing) : std::nullopt;
        if (!target) return std::nullopt;
        prepare();
        scene(*target);
        overlay(*target);
        return submit(*target);
    }

private:
    friend class SceneBindings;
    std::optional<FrameTarget> acquire(bool timing);
    FrameOutcome submit(FrameTarget& target);
    FrameOutcome present(const FrameTarget& target);

    platform::Window& window_;
    bool validation_;
    std::unique_ptr<SceneDevice> scene_;
    std::unique_ptr<Renderer> renderer_;
    std::vector<rhi::Draw> draws_;
    SceneOptions options_;
    Vsync vsync_ = Vsync::On;
    PresentStamp last_;
    std::string description_, loss_;
    bool reset_ = false, vsync_changed_ = false;
    std::filesystem::path screenshot_;
    std::uint32_t max_width_ = 0;
    bool automatic_ = false;
};

} // namespace hailstone::render
