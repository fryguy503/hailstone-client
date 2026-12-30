#include "render/display.h"

#include <format>
#include <stdexcept>

#include "core/file_writer.h"
#include "render/readback.h"
#include "render/renderer.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "render/scene_bindings.h"
#include "render/scene_device.h"

namespace hailstone::render {

namespace {

std::unique_ptr<UpscalerProvider> provider(const SceneServices& api, std::string_view name) {
    return api.load_upscaler_setting(name, platform::upscalers_dir(), platform::cache_dir() / "upscalers");
}

} // namespace

Display::Display(const RendererChoice& choice, platform::Window& window, bool validation,
                 DeviceOptions options, std::string_view setting)
    : window_(window), validation_(validation) {
    if (choice.portable()) {
        renderer_ = choice.start(window, true, validation);
        renderer_->defer_recovery();
        description_ = std::string(renderer_->name());
    } else {
        try {
            const auto& api = choice.scene().services();
            scene_ = api.device(window, validation, options, provider(api, setting), default_vk_context_io());
        } catch (const std::runtime_error& e) {
            if (choice.name() == kDefaultRenderer) throw;
            throw RendererStartError(choice.name(), std::format("The renderer \"{}\" did not start: {}", choice.name(), e.what()));
        }
    }
}

Display::~Display() = default;

VkContext& SceneBindings::context(Display& display) {
    if (!display.scene_) throw std::logic_error("Selected renderer does not record native scene commands");
    return display.scene_->vk();
}

void Display::release_device(DeviceOptions& options) {
    if (scene_) {
        options.disable_sharing |= scene_->vk().sharing_disabled();
        scene_->discard(scene_->vk().services().window(window_));
    }
}

void Display::recreate(DeviceOptions options, std::string_view setting) {
    if (scene_) {
        const auto& api = scene_->vk().services();
        scene_->recreate(api.window(window_), validation_, options, provider(api, setting), default_vk_context_io());
    } else {
        renderer_->restart(vsync_ != Vsync::Off);
        loss_.clear();
        reset_ = vsync_changed_ = false;
    }
}

void Display::note_device_lost(std::string_view reason) {
    if (scene_) scene_->vk().note_device_lost(reason);
    else loss_ = reason.empty() ? "device lost" : reason;
}

void Display::simulate_device_lost() {
    if (scene_) scene_->vk().simulate_device_lost();
    else note_device_lost("simulated loss");
}

void Display::dump_next_frame(std::filesystem::path folder, std::vector<std::string> header) {
    if (scene_) scene_->vk().dump_next_frame(std::move(folder), std::move(header));
    else if (auto* module = portable()) module->dump_next_frame(std::move(folder), std::move(header));
}

void Display::request_renderer_restart(std::string_view reason) {
    if (scene_) scene_->vk().request_renderer_restart(reason);
    else reset_ = true;
}

void Display::set_scene_options(const SceneOptions& options, const std::filesystem::path& shaders) {
    if (scene_) scene_->vk().set_scene_options(options, shaders);
    else {
        options_ = options;
        renderer_->set_msaa(options.msaa);
    }
}

void Display::need_sun_shadow_map(bool needed) {
    if (scene_) scene_->vk().need_sun_shadow_map(needed);
}

void Display::set_zone_post_effects(const std::array<float, 6>& levels, std::uint32_t tint) {
    if (scene_) scene_->vk().set_zone_post_effects(levels, tint);
}

void Display::set_scene_rect(ViewRect r) {
    if (scene_) scene_->vk().set_scene_rect({{r.offset.x, r.offset.y}, {r.extent.width, r.extent.height}});
}

ViewRect Display::active_scene_rect() const {
    if (!scene_) return {{}, swapchain_extent()};
    const auto r = scene_->vk().active_scene_rect();
    return {{r.offset.x, r.offset.y}, {r.extent.width, r.extent.height}};
}

Extent Display::swapchain_made_for() const {
    if (!scene_) return swapchain_extent();
    const auto size = scene_->vk().swapchain_made_for();
    return {size.width, size.height};
}

std::optional<FrameTarget> Display::acquire(bool timing) {
    if (scene_) {
        auto* frame = scene_->acquire(timing);
        if (!frame) return std::nullopt;
        return FrameTarget{{frame->extent.width, frame->extent.height}, frame};
    }
    const auto size = swapchain_extent();
    if (!size.width || !size.height) return std::nullopt;
    // As Vulkan's acquire: the module's frame latency waited for before the frame is built (the Wait phase), and its
    // passes timed while `timing` (the performance window open).
    renderer_->set_gpu_timing(timing);
    renderer_->wait_frame();
    draws_.clear();
    return FrameTarget{size, nullptr, &draws_};
}

FrameOutcome Display::submit(FrameTarget& target) {
    if (scene_) return scene_->vk().end_frame(*target.recording);
    return present(target);
}

bool Display::device_lost() const { return scene_ ? scene_->vk().device_lost() : !device_lost_reason().empty() || reset_; }
bool Display::restart_requested() const {
    return scene_ ? scene_->vk().restart_requested() : device_lost_reason().empty() && reset_;
}
const std::string& Display::device_lost_reason() const {
    if (scene_) return scene_->vk().device_lost_reason();
    return loss_.empty() ? renderer_->device_lost_reason() : loss_;
}
const std::string& Display::gpu_name() const { return scene_ ? scene_->vk().gpu_name() : description_; }
const std::string& Display::gpu_description() const {
    return scene_ ? scene_->vk().gpu_description() : description_;
}
GpuProfile Display::gpu_profile() const { return scene_ ? scene_->vk().gpu_profile() : GpuProfile{}; }
std::vector<HeapUse> Display::heap_use() const {
    if (scene_) return scene_->vk().heap_use();
    return memory_report().heaps;
}
MemoryReport Display::memory_report() const {
    if (scene_) return scene_->vk().memory_report();
    if (renderer_)
        if (auto report = renderer_->memory()) return std::move(*report);
    return {};
}
std::uint64_t Display::frames_begun() const { return scene_ ? scene_->vk().frames_begun() : last_.count; }
PresentStamp Display::last_present() const { return scene_ ? scene_->vk().last_present() : last_; }
const SceneOptions& Display::scene_options() const { return scene_ ? scene_->vk().scene_options() : options_; }
Vsync Display::vsync() const { return scene_ ? scene_->vk().vsync() : vsync_; }
const UpscalerProvider* Display::upscaler_provider() const {
    return scene_ ? scene_->vk().upscaler_provider() : nullptr;
}
const UpscalerProvider* Display::active_upscaler_provider() const {
    return scene_ ? scene_->vk().active_upscaler_provider() : nullptr;
}
std::vector<BuiltInUpscaler> Display::built_in_upscalers() const {
    return scene_ ? scene_->vk().services().built_in_upscalers() : std::vector<BuiltInUpscaler>{};
}
std::uint64_t Display::gpu_sections_serial() const {
    return scene_ ? scene_->vk().gpu_sections_serial() : renderer_ ? renderer_->gpu_sections_serial() : 0;
}
FrameGenStats Display::frame_gen_stats() const {
    return scene_ ? scene_->vk().frame_gen_stats() : FrameGenStats{};
}

FrameWaits Display::frame_waits() const { return scene_ ? scene_->vk().frame_waits() : FrameWaits{}; }
void Display::set_interactive_pacing(bool on) {
    if (scene_) scene_->vk().set_interactive_pacing(on);
}

std::string_view Display::present_mode() const { return scene_ ? scene_->vk().present_mode() : ""; }
bool Display::tile_memory() const { return scene_ && scene_->vk().caps().tile_memory; }
std::span<const GpuSection> Display::gpu_sections() const {
    return scene_ ? scene_->vk().gpu_sections() : renderer_ ? renderer_->gpu_sections() : std::span<const GpuSection>{};
}
// A module's (rhi::kCachesHud, Renderer::hud_cache_valid) or the Vulkan context's.
bool Display::hud_cache_supported() const {
    return renderer_ ? renderer_->caches_hud() : scene_ && scene_->vk().hud_cache_supported();
}
bool Display::hud_cache_valid() const {
    return renderer_ ? renderer_->hud_cache_valid() : scene_ && scene_->vk().hud_cache_valid();
}
bool Display::hud_cache_refresh_pending() const { return scene_ && scene_->vk().hud_cache_refresh_pending(); }
// A module's: whether it times its passes shows only in what it hands back (Renderer::gpu_sections).
bool Display::timestamp_capable() const { return scene_ ? scene_->vk().timestamp_capable() : renderer_ != nullptr; }
bool Display::memory_budget() const {
    if (scene_) return scene_->vk().caps().memory_budget;
    return memory_report().budget_known;
}
void Display::invalidate_hud_cache() {
    if (renderer_) renderer_->invalidate_hud_cache();
    else if (scene_) scene_->vk().invalidate_hud_cache();
}
void Display::wait_idle() { if (scene_) scene_->vk().wait_idle(); }
void Display::reset_history() { if (scene_) scene_->vk().reset_history(); }
void Display::screenshot_generated(bool on) { if (scene_) scene_->vk().screenshot_generated(on); }

bool Display::stream_supported(int max_height) const { return scene_ && scene_->vk().stream_supported(max_height); }

bool Display::stream_frame(const FrameTarget& target, bool capture, std::uint64_t epoch, const StreamConsumer& consume,
                           int max_height) {
    return scene_ && target.recording && scene_->vk().stream_frame(*target.recording, capture, epoch, consume, max_height);
}

void Display::set_vsync(Vsync mode) {
    if (scene_) scene_->vk().set_vsync(mode);
    else if ((mode == Vsync::Off) != (vsync_ == Vsync::Off)) vsync_changed_ = true;
    vsync_ = mode;
}

Extent Display::scene_extent() const {
    if (!scene_) return swapchain_extent();
    const auto size = scene_->vk().scene_extent();
    return {size.width, size.height};
}

std::uint32_t Display::scene_samples() const {
    return scene_ ? static_cast<std::uint32_t>(scene_->vk().scene_samples()) : 1u;
}

Extent Display::swapchain_extent() const {
    if (scene_) {
        const auto extent = scene_->vk().swapchain_extent();
        return {extent.width, extent.height};
    }
    Extent extent{};
    window_.framebuffer_size(extent.width, extent.height);
    return extent;
}

bool Display::request_screenshot(std::filesystem::path path, std::uint32_t max_width, ScreenshotMode mode) {
    if (scene_) return scene_->vk().request_screenshot(std::move(path), max_width, mode);
    screenshot_ = std::move(path);
    max_width_ = max_width;
    automatic_ = mode == ScreenshotMode::Automatic;
    return !screenshot_.empty();
}

FrameOutcome Display::present(const FrameTarget& target) {
    const auto [width, height] = target.size;
    if (vsync_changed_ && !device_lost()) {
        renderer_->restart(vsync_ != Vsync::Off);
        vsync_changed_ = false;
    }
    std::vector<std::byte> capture;
    if (!screenshot_.empty()) capture.resize(std::size_t(width) * height * 4);
    const auto pixels = std::span(reinterpret_cast<std::uint8_t*>(capture.data()), capture.size());
    if (!renderer_->present(width, height, *target.draws, target.clear, pixels, target.effects,
                            target.rings, target.flora, target.actors, target.zone,
                            target.objects, target.particles, target.hud)) return {};
    ++last_.count;
    last_.at = std::chrono::steady_clock::now();
    if (!capture.empty()) {
        auto path = std::exchange(screenshot_, {});
        core::file_writer().post(path, [path, width, height, rgba = std::move(capture), maximum = max_width_,
                                        automatic = automatic_, taken = std::time(nullptr)]() mutable {
            save_readback(path, std::move(rgba), {width, height}, false, maximum, automatic, taken, {});
        });
    }
    return {true, true};
}

} // namespace hailstone::render
