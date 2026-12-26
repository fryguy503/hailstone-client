#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "render/device_status.h"
#include "render/gpu_timer.h"
#include "render/rhi.h"

namespace hailstone::assets {
struct Image;
}

namespace hailstone::render {

// The presents a module made since the last Renderer::take_present_stats, as a frame-rate overlay counts them: the
// intervals between presents (rhi::kTimingInterval) in 0.1 ms buckets (the last for 50 ms and more), their total and
// the slowest; the frames shown for more than one refresh (rhi::kTimingRefreshes) and the most refreshes one stayed
// up; the GPU's slowest frame; and the slowest presents, slowest first, each with where its module's submit spent
// the time (rhi::Frame::timings: its interval, wait, prepare, record, execute and present, GPU frame, refreshes).
struct PresentStats {
    static constexpr std::size_t kBuckets = 501, kSlowest = 16;
    struct Slow {
        float interval = 0.0f, wait = 0.0f, prepare = 0.0f, record = 0.0f, present = 0.0f, gpu = 0.0f, refreshes = 0.0f;
    };
    std::array<Slow, kSlowest> slowest{};
    std::size_t slow_count = 0;
    std::uint64_t presents = 0;
    std::array<std::uint32_t, kBuckets> intervals{};
    double total_ms = 0.0;
    float slowest_ms = 0.0f;
    std::uint64_t held = 0;
    float most_refreshes = 0.0f;
    float gpu_slowest_ms = 0.0f;
};

// A module's rhi::Memory as the performance window shows it: its heaps and named parts, the counts clamped to their
// arrays and each name cut at its zero or its array's end.
MemoryReport module_memory_report(const rhi::Memory& memory);

// One owner for a draw-list module's device and its resource names. Names in scene batches and
// UI draw lists stay valid across a device reset. A backend sees only its own handles.
class Renderer {
public:
    Renderer(const rhi::Backend& backend, const rhi::DeviceOptions& options);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    std::string_view name() const;
    // The module draws the characters (rhi::kDrawsActors): give it an rhi::Actors, else their draws.
    bool draws_actors() const;
    // The module draws the zone (rhi::kDrawsZone): give it an rhi::Zone, else its draws.
    bool draws_zone() const;
    // Its zone shaders read the ground's detail layers (rhi::kReadsGroundLayers, rhi::Zone::ground_layers).
    bool reads_ground_layers() const;
    // The module draws the world's objects (rhi::kDrawsObjects): give it an rhi::Objects, else their draws.
    bool draws_objects() const;
    // The module draws the particles (rhi::kDrawsParticles): give it an rhi::Particles, else their draws.
    bool draws_particles() const;
    // The module keeps its shadow atlas between frames (rhi::kKeepsShadows): a frame may keep cascades in it
    // (rhi::Effects::shadow_keep, render/portable_effects.h keep_shadows).
    bool keeps_shadows() const;
    // The module keeps a shadow map for the zone's lights and draws the zone into it (rhi::kDrawsLampShadows,
    // rhi::Effects::lamp_size, rhi::Zone::lamp_faces).
    bool draws_lamp_shadows() const;
    // The module tests a name plate's text against the scene's depth (rhi::kDepthTestsPlates, rhi::kPlateSurface).
    bool depth_tests_plates() const;
    // Its lamp caches read back one at a time (rhi::LampRead; render/lamp_shadow_plan.h): ask before a present for cube
    // `cube`, `tag` to come back with it (the next present alone; the module takes it when no read is in flight); a
    // read the module gave back since the last take, its texels (the six faces, rows of `size` 16-bit unorm depths)
    // valid until the next present.
    void ask_lamp_read(std::uint32_t cube, std::uint64_t tag);
    struct LampTexels {
        std::uint64_t tag = 0;
        std::uint32_t size = 0;
        std::span<const std::uint16_t> texels;
    };
    std::optional<LampTexels> take_lamp_read();
    // The device sets a draw's shading rate (rhi::kShadesCoarse): it may draw the zone's light pass (rhi::Zone::light).
    // False with no device.
    bool shades_coarse() const;
    // Changes whenever the atlas may not hold what the frames before drew: a device made (or made again) and a frame
    // not drawn. Kept cascades are drawn afresh when it changes.
    std::uint64_t shadow_epoch() const;
    // The module keeps the HUD as an image between repaints (rhi::kCachesHud, rhi::Hud). hud_cache_valid: it holds a
    // HUD painted by a frame drawn at the size of the last one, on this device, since the last invalidate (a frame
    // asking to reuse it otherwise shows no HUD and the next repaints).
    bool caches_hud() const;
    bool hud_cache_valid() const;
    void invalidate_hud_cache();
    // The presents since the last call (PresentStats), the count started again.
    PresentStats take_present_stats();
    // What the module's device holds now (rhi::Device::memory), as module_memory_report reads it; none with no device
    // or a module that does not say.
    std::optional<MemoryReport> memory() const;
    // The largest sun atlas the module takes (rhi::Device::shadow_atlas_max; 4096 where it does not say or there is no
    // device): two cascades a side, so half of it each.
    std::uint32_t shadow_atlas_max() const;
    // /debug_framedump: the next frame drawn asks the module for what it can show of it (rhi::FrameDump), written
    // under `folder` through the file thread: frame.txt (its log, then a line per image) and <name>.f32 per image
    // (width x height little-endian floats, rows top first). A module that dumps nothing leaves frame.txt with the
    // host's lines alone. `header`: lines the caller puts first (the camera, the frame's terms).
    void dump_next_frame(std::filesystem::path folder, std::vector<std::string> header = {});
    bool dump_pending() const;
    // While a dump is pending: a line for its header, from the code building the frame (the frame's own terms).
    void dump_note(std::string line);
    // The passes' GPU time (rhi::GpuPasses), for the performance window, as VkContext's: asked of the module while
    // `on` (the window open). gpu_sections is the last frame the module read back, a frame or two old, its names
    // kept for the renderer's life (GpuSection's are compared by address); gpu_sections_serial counts the frames read.
    void set_gpu_timing(bool on);
    // /debug_gpu_skip (temporary): every frame from now on asks the module to leave out rhi::Frame::skip's passes.
    // gpu_skip_bit: the switch a pass's name (as the command takes it) names, 0 for none.
    void set_gpu_skip(std::uint32_t passes);
    std::uint32_t gpu_skip() const;
    static std::uint32_t gpu_skip_bit(std::string_view name);
    static std::span<const std::pair<std::string_view, std::uint32_t>> gpu_skip_names();
    std::span<const GpuSection> gpu_sections() const;
    std::uint64_t gpu_sections_serial() const;
    rhi::Buffer vertices(std::span<const rhi::Vertex> data);
    rhi::Buffer indices(std::span<const std::uint32_t> data);
    // Made again each frame (rhi::BufferKind::FrameVertex, FrameIndex). No copy of the vertices is kept here: after a
    // device reset they come back as zeros (nothing drawn) until the next frame replaces them.
    rhi::Buffer frame_vertices(std::span<const rhi::Vertex> data);
    rhi::Buffer frame_indices(std::span<const std::uint32_t> data);
    // Bytes the module's shaders read as they are (rhi::BufferKind::Raw): a multiple of four, kept for a reset.
    rhi::Buffer raw(std::span<const std::byte> bytes);
    rhi::Texture texture(std::uint32_t width, std::uint32_t height, std::span<const std::byte> rgba);
    rhi::Texture material_texture(std::uint32_t width, std::uint32_t height, std::span<const std::byte> rgba);
    // An image as it is stored: RGBA8 or a BC format, its levels drawn as they are (prepared already, as
    // render/texture_prepare.h prepares them) and kept for a reset. A module with rhi::Device::image takes it in its own
    // format; else a BC image is decoded to RGBA8 here, its chain uploaded where the module takes one (mipped_texture).
    // Throws std::invalid_argument for an incomplete image (render::texture_image_complete).
    rhi::Texture image(const assets::Image& image);
    // The same, taking the image's levels instead of copying them (kept for a reset): for a caller done with it.
    rhi::Texture image(assets::Image&& image);
    bool has_texture(rhi::Texture texture) const;
    void release(rhi::Buffer buffer);
    void release(rhi::Texture texture);

    // A false result means there was no usable surface this frame (e.g. minimized).
    // The optional capture is synchronous. It receives the exact frame presented.
    bool present(std::uint32_t width, std::uint32_t height, std::span<const rhi::Draw> draws,
                 const float (&clear)[4], std::span<std::uint8_t> capture = {},
                 const rhi::Effects* effects = nullptr, const rhi::Rings* rings = nullptr,
                 const rhi::Flora* flora = nullptr, const rhi::Actors* actors = nullptr,
                 const rhi::Zone* zone = nullptr, const rhi::Objects* objects = nullptr,
                 const rhi::Particles* particles = nullptr, const rhi::Hud& hud = {});
    void restart(bool vsync);
    // Before building a frame: rhi::Device::wait_frame, where the module has it (asleep until it can take the frame).
    void wait_frame();
    // Live clients recover between frames. Standalone tools retry the submission once.
    void defer_recovery();
    const std::string& device_lost_reason() const;
    void set_msaa(std::uint32_t samples) { msaa_ = samples; }
    std::uint32_t msaa() const { return msaa_; } // as asked; the module may draw with fewer

private:
    std::uint32_t msaa_ = 1;
    struct State;
    std::unique_ptr<State> state_;
    rhi::Buffer buffer(rhi::BufferKind kind, std::span<const std::byte> bytes);
};

} // namespace hailstone::render
