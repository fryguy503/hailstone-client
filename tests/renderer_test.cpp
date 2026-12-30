#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "render/portable_effects.h"
#include "core/file_writer.h"
#include "core/frame_sections.h"
#include "core/worker_pool.h"
#include "render/particle_build.h"
#include "assets/sky.h"
#include "assets/texture.h"
#include "assets/zone.h"
#include "render/atmosphere.h"
#include "render/clouds.h"
#include "render/contact_sun.h"
#include "render/horizon.h"
#include "render/lamp_shadow_plan.h"
#include "render/scene_lighting.h"
#include "render/scene_options.h"
#include "core/png_write.h"
#include "game/scene_light.h"
#include "render/camera.h"
#include "scratch_dir.h"
#include "render/portable_zone.h"
#include "render/post_settings.h"
#include "render/renderer.h"
#include "render/target_ring.h"
#include "render/weather_look.h"
#include "render/object_build.h"
#include "render/object_plan.h"
#include "render/zone_build.h"
#include "render/zone_draw_plan.h"
#include "render/device_status.h"
#include "ui/imgui_renderer.h"
#include "app/nameplate_module.h"
#include "render/vk_context.h"
#include "ui/texture_ids.h"
#include "ui/ui_textures.h"

using namespace hailstone;
using namespace hailstone::render::rhi;

namespace {
constexpr float clear[]{0.25f, 0.5f, 0, 1};
constexpr std::array<std::uint32_t, 3> triangle{0, 1, 2};
constexpr std::array<std::byte, 4> pixel{std::byte{8}, std::byte{31}, std::byte{45}, std::byte{255}};

// Each creation issues fresh native handles. The renderer must replay its own
// copies of uploads and translate the original draw list before resubmitting.
struct Recorder {
    Device device{};
    int creates = 0, destroys = 0, uploads = 0, submits = 0;
    int fail_upload = 0, lose_uploads = 0;
    bool refuse = false, incomplete = false;
    std::uint64_t next = 100;
    std::uint32_t width = 0, height = 0, vsync = 0, msaa = 0;
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<std::uint8_t> texels;
    Buffer vb{}, ib{};
    BufferKind vb_kind{}, ib_kind{}; // as the last upload of each named them
    Texture image{};
    std::vector<std::uint64_t> freed_buffers, freed_textures;
    std::vector<Draw> commands;
    std::vector<Status> results;
    std::optional<Rings> rings; // the last frame's target rings, as the module was given them
    std::optional<Flora> flora; // and its flora
    std::optional<Actors> actors; // and its characters, with their parts and textures copied
    std::vector<ActorPart> actor_parts;
    std::vector<Texture> actor_textures;
    std::optional<Zone> zone; // and its zone, with its runs and textures copied
    std::vector<ZoneRun> zone_runs;
    std::vector<Texture> zone_textures;
    std::optional<Objects> objects; // and its objects, with their parts and textures copied
    std::vector<ObjectPart> object_parts;
    std::vector<Texture> object_textures;
    std::optional<Particles> particles; // and its particles, with their textures copied
    // and the host's workers it was lent (Frame::parallel)
    void (*parallel)(void*, std::uint32_t, void (*)(void*, std::uint32_t), void*) = nullptr;
    void* parallel_context = nullptr;
    std::uint32_t parallel_lanes = 0;
    Hud hud{}; // and its HUD's (Frame::hud)
    float present_interval = 0.0f, present_refreshes = 0.0f; // the timings it reports
    bool waits_for_frames = false; // offers Device::wait_frame
    int dumps = 0; // frames that asked for a dump (Frame::dump); each is given a line and a 2 x 2 image
    bool timed = false;      // the last frame asked for its passes' times (Frame::gpu_passes)
    std::uint32_t skip = 0;  // the last frame's Frame::skip
    GpuPasses passes{};      // what it hands back there
    PrepareSteps prepare{};  // and its prepare's parts (Frame::prepare_steps)
    int frame_waits = 0;
    std::vector<Texture> particle_textures;
    std::vector<std::byte> raw; // the last raw buffer's bytes
    Buffer raw_buffer{};
    bool images = false; // offers Device::image
    std::uint32_t features = kDrawsActors | kDrawsZone | kDrawsObjects; // Backend::features
    // The last frame's lamp read as asked (Frame::lamp_read), and a read to give back with the next submit.
    LampRead lamp_asked{};
    std::vector<std::uint16_t> lamp_give;
    std::uint64_t lamp_give_tag = 0;
    std::uint32_t lamp_give_size = 0;
    std::uint32_t abilities = 0; // Device::abilities
    std::uint32_t atlas_max = 0; // Device::shadow_atlas_max
    int image_calls = 0;
    TextureFormat image_format{};
    std::uint32_t image_width = 0;
    std::vector<std::vector<std::uint8_t>> image_levels; // the last Device::image's levels

    bool reject_upload(Error& error) {
        ++uploads;
        if (lose_uploads == 0) return uploads == fail_upload;
        --lose_uploads;
        error.status = Status::DeviceLost;
        return true;
    }

    static Buffer buffer(void* self, BufferKind kind, const void* data, std::uint64_t bytes, Error& error) {
        auto& r = *static_cast<Recorder*>(self);
        if (r.reject_upload(error)) return {};
        const auto size = static_cast<std::size_t>(bytes);
        if (kind == BufferKind::Raw) {
            const auto* from = static_cast<const std::byte*>(data);
            r.raw.assign(from, from + size);
            r.raw_buffer = {r.next++};
            return r.raw_buffer;
        }
        if (kind == BufferKind::Vertex || kind == BufferKind::FrameVertex) {
            r.vertices.resize(size / sizeof(Vertex));
            std::memcpy(r.vertices.data(), data, size);
            r.vb_kind = kind;
            r.vb = {r.next++};
            return r.vb;
        }
        r.indices.resize(size / sizeof(std::uint32_t));
        std::memcpy(r.indices.data(), data, size);
        r.ib_kind = kind;
        r.ib = {r.next++};
        return r.ib;
    }

    static Texture texture(void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t* data, Error& error) {
        auto& r = *static_cast<Recorder*>(self);
        if (r.reject_upload(error)) return {};
        r.texels.assign(data, data + std::size_t{w} * h * 4);
        r.image = {r.next++};
        return r.image;
    }

    static Texture image_call(void* self, TextureFormat format, std::uint32_t w, std::uint32_t h,
                              const std::uint8_t* const* levels, std::uint32_t count, Error& error) {
        auto& r = *static_cast<Recorder*>(self);
        if (r.reject_upload(error)) return {};
        ++r.image_calls;
        r.image_format = format;
        r.image_width = w;
        r.image_levels.clear();
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto bytes = assets::mip_size(static_cast<assets::PixelFormat>(format), w, h);
            r.image_levels.emplace_back(levels[i], levels[i] + bytes);
            w = std::max(1u, w / 2);
            h = std::max(1u, h / 2);
        }
        r.image = {r.next++};
        return r.image;
    }

    static Status submit(void* self, const Frame& frame, Error&) {
        auto& r = *static_cast<Recorder*>(self);
        const auto index = static_cast<std::size_t>(r.submits++);
        r.msaa = frame.msaa;
        if (frame.lamp_read) {
            r.lamp_asked = *frame.lamp_read;
            if (!r.lamp_give.empty()) {
                frame.lamp_read->done = 1;
                frame.lamp_read->done_tag = r.lamp_give_tag;
                frame.lamp_read->size = r.lamp_give_size;
                frame.lamp_read->texels = r.lamp_give.data();
            }
        }
        r.commands.clear();
        if (frame.count) r.commands.assign(frame.draws, frame.draws + frame.count);
        r.rings = frame.rings ? std::optional<Rings>(*frame.rings) : std::nullopt;
        r.flora = frame.flora ? std::optional<Flora>(*frame.flora) : std::nullopt;
        r.actors = frame.actors ? std::optional<Actors>(*frame.actors) : std::nullopt;
        r.actor_parts.clear();
        r.actor_textures.clear();
        if (frame.actors) {
            r.actor_parts.assign(frame.actors->parts, frame.actors->parts + frame.actors->part_count);
            r.actor_textures.assign(frame.actors->textures, frame.actors->textures + frame.actors->texture_count);
        }
        r.zone = frame.zone ? std::optional<Zone>(*frame.zone) : std::nullopt;
        r.zone_runs.clear();
        r.zone_textures.clear();
        if (frame.zone) {
            r.zone_runs.assign(frame.zone->runs, frame.zone->runs + frame.zone->run_count);
            r.zone_textures.assign(frame.zone->textures, frame.zone->textures + frame.zone->texture_count);
        }
        r.objects = frame.objects ? std::optional<Objects>(*frame.objects) : std::nullopt;
        r.object_parts.clear();
        r.object_textures.clear();
        if (frame.objects) {
            r.object_parts.assign(frame.objects->parts, frame.objects->parts + frame.objects->part_count);
            r.object_textures.assign(frame.objects->textures,
                                     frame.objects->textures + frame.objects->texture_count);
        }
        r.particles = frame.particles ? std::optional<Particles>(*frame.particles) : std::nullopt;
        r.parallel = frame.parallel;
        r.parallel_context = frame.parallel_context;
        r.parallel_lanes = frame.parallel_lanes;
        r.hud = frame.hud;
        r.timed = frame.gpu_passes != nullptr;
        r.skip = frame.skip;
        if (frame.gpu_passes) *frame.gpu_passes = r.passes;
        if (frame.prepare_steps) *frame.prepare_steps = r.prepare;
        if (frame.dump) {
            ++r.dumps;
            constexpr std::string_view line = "module line";
            frame.dump->line(frame.dump->context, line.data(), line.size());
            const float pixels[6]{1, 2, 99, 3, 4, 99}; // two rows of three floats, two used
            frame.dump->image(frame.dump->context, "depth", 2, 2, pixels, 3);
        }
        if (frame.timings) { // what a module reports of its submit
            frame.timings[kTimingRecord] = 2.5f;
            frame.timings[kTimingInterval] = r.present_interval;
            frame.timings[kTimingRefreshes] = r.present_refreshes;
        }
        r.particle_textures.clear();
        if (frame.particles)
            r.particle_textures.assign(frame.particles->textures,
                                       frame.particles->textures + frame.particles->texture_count);
        const auto result = index < r.results.size() ? r.results[index] : Status::Ok;
        if (result == Status::Ok && frame.capture) frame.capture[0] = 42;
        return result;
    }

    static Device* create(const DeviceOptions& options, Error&) {
        auto& r = *static_cast<Recorder*>(options.sdl_window);
        ++r.creates;
        if (r.refuse) return nullptr;
        r.width = options.width;
        r.height = options.height;
        r.vsync = options.vsync;
        r.device = {
            &r, buffer, texture,
            [](void* p, Buffer b) { static_cast<Recorder*>(p)->freed_buffers.push_back(b.id); },
            [](void* p, Texture t) { static_cast<Recorder*>(p)->freed_textures.push_back(t.id); },
            r.incomplete ? nullptr : submit
        };
        if (r.images) r.device.image = image_call;
        if (r.waits_for_frames) r.device.wait_frame = [](void* p) { ++static_cast<Recorder*>(p)->frame_waits; };
        r.device.abilities = r.abilities;
        r.device.shadow_atlas_max = r.atlas_max;
        return &r.device;
    }

    static void destroy(Device* d) { ++static_cast<Recorder*>(d->self)->destroys; }

    render::Renderer open() {
        const Backend api{kVersion, "test", "record", create, destroy, Surface::Native, features};
        return render::Renderer(api,
                                {.sdl_window = this});
    }
};

Draw upload(render::Renderer& renderer) {
    std::array<Vertex, 3> v{};
    v[2].x = 0.75f;
    Draw draw{};
    draw.vertices = renderer.vertices(v);
    draw.indices = renderer.indices(triangle);
    draw.texture = renderer.texture(1, 1, pixel);
    draw.index_count = 3;
    return draw;
}

assets::Mesh panel(float z, assets::BlendMode mode = assets::BlendMode::Opaque) {
    assets::Mesh mesh;
    mesh.vertices = {{{-0.25f, -0.25f, z}}, {{0.25f, -0.25f, z}}, {{0, 0.25f, z}}};
    mesh.vertices[0].uv = {0.125f, 0.75f};
    mesh.vertices[1].color = 0xff332211u;
    mesh.indices.assign(triangle.begin(), triangle.end());
    mesh.parts.push_back({0, 3, 0});
    mesh.materials.emplace_back().blend = mode;
    return mesh;
}
} // namespace

TEST_CASE("Portable renderer: failure during creation or an incomplete table cleans up exactly once") {
    Recorder r;
    r.refuse = true;
    CHECK_THROWS_AS(r.open(), std::runtime_error);
    CHECK(r.destroys == 0);
    r.refuse = false;
    r.incomplete = true;
    CHECK_THROWS_AS(r.open(), std::runtime_error);
    CHECK(r.destroys == 1);
    r.incomplete = false;
    {
        auto renderer = r.open();
        CHECK(renderer.name() == "record");
    }
    CHECK(r.creates == 3);
    CHECK(r.destroys == 2);
}

TEST_CASE("Portable renderer: malformed uploads, invalid handles and short captures never reach submit") {
    Recorder r;
    auto renderer = r.open();
    CHECK_THROWS_AS(renderer.vertices({}), std::invalid_argument);
    CHECK_THROWS_AS(renderer.indices({}), std::invalid_argument);
    CHECK_THROWS_AS(renderer.texture(1, 0, {}), std::invalid_argument);
    CHECK_THROWS_AS(renderer.texture(2, 2, pixel), std::invalid_argument);
    CHECK_THROWS_AS(renderer.texture(UINT32_MAX, UINT32_MAX, {}), std::invalid_argument);
    CHECK(r.uploads == 0);
    const Draw valid = upload(renderer);
    REQUIRE(renderer.has_texture(valid.texture));
    CHECK_FALSE(renderer.has_texture({valid.vertices.id}));
    std::array<std::uint8_t, 3> short_capture{};
    CHECK_THROWS_AS(renderer.present(1, 1, {}, clear, short_capture), std::invalid_argument);
    CHECK_FALSE(renderer.present(0, 1, {}, clear));
    Draw bad = valid;
    auto present = [&] { return renderer.present(16, 16, std::span(&bad, 1), clear); };
    bad.vertices = valid.indices;
    CHECK_THROWS_AS(present(), std::logic_error);
    bad = valid;
    bad.texture = {valid.vertices.id};
    CHECK_THROWS_AS(present(), std::logic_error);
    bad = valid;
    bad.first_index = UINT32_MAX;
    CHECK_THROWS_AS(present(), std::logic_error);
    bad = valid;
    bad.blend = static_cast<Blend>(99);
    CHECK_THROWS_AS(present(), std::logic_error);
    bad = valid;
    renderer.release(Texture{bad.vertices.id});
    renderer.release(Buffer{bad.texture.id});
    CHECK(r.freed_buffers.empty());
    CHECK(r.freed_textures.empty());
    renderer.release(valid.texture);
    renderer.release(valid.texture);
    CHECK_FALSE(renderer.has_texture(valid.texture));
    CHECK_THROWS_AS(present(), std::logic_error);
    REQUIRE(r.freed_textures.size() == 1);
    CHECK(r.freed_textures.front() == r.image.id);
    CHECK(r.submits == 0);
}

TEST_CASE("Portable renderer: signed base vertex checks only the selected indices") {
    Recorder r;
    auto renderer = r.open();
    Draw draw = upload(renderer);
    auto present = [&] { return renderer.present(8, 8, std::span(&draw, 1), clear); };
    draw.vertex_offset = -1;
    CHECK_THROWS_AS(present(), std::invalid_argument);
    draw.vertex_offset = 1;
    CHECK_THROWS_AS(present(), std::invalid_argument);
    constexpr std::array<std::uint32_t, 6> shifted{UINT32_MAX, 0, 1, 5, 7, 6};
    draw.indices = renderer.indices(shifted);
    draw.vertex_offset = 1; // UINT32_MAX must not wrap to vertex zero.
    CHECK_THROWS_AS(present(), std::invalid_argument);
    CHECK(r.submits == 0);
    draw.first_index = 3;
    draw.vertex_offset = -5;
    REQUIRE(present());
    REQUIRE(r.commands.size() == 1);
    CHECK(r.commands[0].first_index == 3);
    CHECK(r.commands[0].vertex_offset == -5);
    draw.vertex_offset = INT32_MIN;
    CHECK_THROWS_AS(present(), std::invalid_argument);
    CHECK(r.submits == 1);
}

TEST_CASE("Portable renderer: loss replays only live resources and retries once with fresh device handles") {
    Recorder r;
    auto renderer = r.open();
    r.fail_upload = 1;
    CHECK_THROWS_AS(renderer.indices(triangle), std::runtime_error);
    const auto extra = renderer.texture(1, 1, pixel);
    renderer.release(extra);
    const auto draw = upload(renderer);
    const auto original_vb = r.vb;
    const auto original_native_texture = r.image;
    r.results = {Status::DeviceLost, Status::Ok, Status::Skip, Status::Failed, Status::DeviceLost, Status::DeviceLost};
    std::array<std::uint8_t, 24> capture{};
    const auto present = [&] { return renderer.present(3, 2, std::span(&draw, 1), clear, capture); };
    REQUIRE(present());
    CHECK(capture.front() == 42);
    CHECK(r.submits == 2);
    CHECK(r.creates == 2);
    CHECK(r.destroys == 1);
    CHECK(r.uploads == 8);
    CHECK(r.width == 3);
    CHECK(r.height == 2);
    REQUIRE(r.commands.size() == 1);
    CHECK(r.commands[0].vertices.id == r.vb.id);
    CHECK(r.commands[0].vertices.id != original_vb.id);
    CHECK(r.commands[0].indices.id == r.ib.id);
    CHECK(r.commands[0].texture.id == r.image.id);
    CHECK(r.commands[0].texture.id != original_native_texture.id);
    CHECK(renderer.has_texture(draw.texture));
    REQUIRE(r.vertices.size() == 3);
    CHECK(r.vertices.back().x == 0.75f);
    CHECK((r.indices == std::vector<std::uint32_t>{0, 1, 2}));
    CHECK((r.texels == std::vector<std::uint8_t>{8, 31, 45, 255}));
    CHECK_FALSE(present());
    CHECK_THROWS_AS(present(), std::runtime_error);
    CHECK(r.creates == 2);
    CHECK_THROWS_AS(present(), std::runtime_error);
    CHECK(r.creates == 3);
    CHECK(r.submits == 6);
}

TEST_CASE("Portable renderer: an image goes up in its own format where the module takes it, else as RGBA8") {
    // A white BC1 chain: colour 0 white, colour 1 black, every texel index 0.
    assets::Image bc;
    bc.width = bc.height = 4;
    bc.format = assets::PixelFormat::BC1;
    const std::vector<std::byte> block{std::byte{0xff}, std::byte{0xff}, {}, {}, {}, {}, {}, {}};
    bc.mips = {block, block, block};

    SUBCASE("a module without Device::image gets level zero decoded") {
        Recorder r;
        auto renderer = r.open();
        const auto texture = renderer.image(bc);
        CHECK(renderer.has_texture(texture));
        CHECK(r.image_calls == 0);
        CHECK((r.texels == std::vector<std::uint8_t>(64, 255)));
    }
    SUBCASE("a moved image goes up as a copied one, its levels kept for a reset without a copy") {
        Recorder r;
        r.images = true;
        auto renderer = r.open();
        auto moved = bc;
        const auto texture = renderer.image(std::move(moved));
        CHECK(renderer.has_texture(texture));
        CHECK(r.image_calls == 1);
        CHECK(r.image_format == TextureFormat::BC1);
        REQUIRE(r.image_levels.size() == 3);
        renderer.restart(false); // replayed from the levels it took
        CHECK(r.image_calls == 2);
        REQUIRE(r.image_levels.size() == 3);
        CHECK(r.image_levels[0][0] == 0xff);
    }
    SUBCASE("a module with it gets the blocks, again after a reset") {
        Recorder r;
        r.images = true;
        auto renderer = r.open();
        (void)renderer.image(bc);
        CHECK(r.image_calls == 1);
        CHECK(r.image_format == TextureFormat::BC1);
        CHECK(r.image_width == 4);
        REQUIRE(r.image_levels.size() == 3);
        CHECK(r.image_levels[2].size() == 8);
        CHECK(r.image_levels[0][0] == 0xff);
        renderer.restart(false);
        CHECK(r.image_calls == 2);
        CHECK(r.image_format == TextureFormat::BC1);
        CHECK(r.image_levels.size() == 3);
    }
    SUBCASE("blocks not whole at level zero are decoded first") {
        Recorder r;
        r.images = true;
        auto renderer = r.open();
        assets::Image odd = bc;
        odd.width = odd.height = 6;
        odd.mips = {std::vector<std::byte>(32)};
        for (std::size_t i = 0; i < 32; i += 8) odd.mips[0][i] = odd.mips[0][i + 1] = std::byte{0xff};
        (void)renderer.image(odd);
        CHECK(r.image_format == TextureFormat::RGBA8);
        REQUIRE(r.image_levels.size() == 1);
        CHECK((r.image_levels[0] == std::vector<std::uint8_t>(144, 255)));
    }
    SUBCASE("an incomplete image is refused before the module") {
        Recorder r;
        r.images = true;
        auto renderer = r.open();
        assets::Image cut = bc;
        cut.mips[1].pop_back();
        CHECK_THROWS_AS(renderer.image(cut), std::invalid_argument);
        cut = bc;
        cut.mips.push_back(block); // more levels than the chain has
        CHECK_THROWS_AS(renderer.image(cut), std::invalid_argument);
        CHECK(r.image_calls == 0);
    }
}

TEST_CASE("Portable renderer: a frame's buffers reach the module as such, are checked, and come back as zeros") {
    Recorder r;
    auto renderer = r.open();
    std::array<Vertex, 3> v{};
    v[2].x = 0.75f;
    Draw draw{};
    draw.vertices = renderer.frame_vertices(v);
    CHECK(r.vb_kind == BufferKind::FrameVertex);
    draw.indices = renderer.frame_indices(triangle);
    CHECK(r.ib_kind == BufferKind::FrameIndex);
    draw.texture = renderer.texture(1, 1, pixel);
    draw.index_count = 3;
    CHECK_THROWS_AS(renderer.frame_vertices({}), std::invalid_argument);
    REQUIRE(renderer.present(4, 4, std::span(&draw, 1), clear));
    REQUIRE(r.commands.size() == 1);
    CHECK(r.commands[0].vertices.id == r.vb.id);
    // The bounds are the frame buffer's: one vertex past them is refused before the module sees it.
    Draw past = draw;
    past.vertex_offset = 1;
    CHECK_THROWS_AS(renderer.present(4, 4, std::span(&past, 1), clear), std::invalid_argument);
    // A loss: the vertices were not kept, so the new device gets as many zeros (nothing drawn); the indices were.
    const auto before = r.submits;
    r.results.assign(static_cast<std::size_t>(before), Status::Ok); // by submit number
    r.results.push_back(Status::DeviceLost);
    REQUIRE(renderer.present(4, 4, std::span(&draw, 1), clear));
    CHECK(r.submits == before + 2);
    CHECK(r.vb_kind == BufferKind::FrameVertex);
    REQUIRE(r.vertices.size() == 3);
    CHECK(r.vertices[2].x == 0.0f);
    CHECK((r.indices == std::vector<std::uint32_t>{0, 1, 2}));
    CHECK(r.commands[0].vertices.id == r.vb.id);
    renderer.release(draw.vertices);
    renderer.release(draw.indices);
}

TEST_CASE("Portable renderer: failed recovery tears down the partial device and can restart later") {
    Recorder r;
    auto renderer = r.open();
    const auto draw = upload(renderer);
    r.fail_upload = r.uploads + 2;
    CHECK_THROWS_AS(renderer.restart(false), std::runtime_error);
    CHECK(r.destroys == 2);
    CHECK_THROWS_AS(renderer.present(2, 2, {}, clear), std::runtime_error);
    CHECK_THROWS_AS(renderer.texture(1, 1, pixel), std::runtime_error);
    renderer.restart(false);
    CHECK(r.vsync == 0);
    CHECK(renderer.present(2, 2, std::span(&draw, 1), clear));
    CHECK(r.creates == 3);
}

TEST_CASE("Portable renderer: loss during upload replays the new resource along with previous ones") {
    Recorder r;
    auto renderer = r.open();
    const auto original = upload(renderer);
    const auto old_vertex = r.vb.id;
    const auto old_texture = r.image.id;
    std::array<Draw, 2> draws{original, original};
    r.lose_uploads = 1;
    SUBCASE("Buffer") {
        draws[1].indices = renderer.indices(triangle);
        CHECK(draws[1].indices.id != original.indices.id);
    }
    SUBCASE("Texture") {
        draws[1].texture = renderer.texture(1, 1, pixel);
        CHECK(draws[1].texture.id != original.texture.id);
        CHECK(renderer.has_texture(draws[1].texture));
    }
    CHECK(r.creates == 2);
    CHECK(r.destroys == 1);
    CHECK(r.uploads == 8);
    REQUIRE(renderer.present(8, 8, draws, clear));
    REQUIRE(r.commands.size() == 2);
    CHECK(r.commands[0].vertices.id != old_vertex);
    CHECK(r.commands[0].texture.id != old_texture);
    CHECK(r.commands[0].vertices.id == r.commands[1].vertices.id);
    CHECK((r.commands[0].indices.id != r.commands[1].indices.id ||
           r.commands[0].texture.id != r.commands[1].texture.id));
}

TEST_CASE("Portable renderer: a second loss during upload aborts recovery and discards the failed upload") {
    Recorder r;
    auto renderer = r.open();
    const auto draw = upload(renderer);
    r.lose_uploads = 2;
    CHECK_THROWS_AS(renderer.texture(1, 1, pixel), std::runtime_error);
    CHECK(r.creates == 2);
    CHECK(r.destroys == 2);
    CHECK_THROWS_AS(renderer.present(8, 8, {}, clear), std::runtime_error);
    const auto before = r.uploads;
    renderer.restart(true);
    CHECK(r.uploads == before + 3);
    CHECK(renderer.present(8, 8, std::span(&draw, 1), clear));
}

TEST_CASE("Portable renderer UI: Lua IDs survive device resets and retire only on successful replacement") {
    Recorder r;
    auto renderer = r.open();
    const auto before = ui::texture_id_removals();
    void* replacement = nullptr;
    {
        ui::PortableUiTexture image;
        image.upload(renderer, 1, 1, pixel);
        auto* original = image.id();
        REQUIRE(ui::texture_id_live(original));
        renderer.restart(false);
        CHECK(image.id() == original);
        CHECK(ui::texture_id_live(original));
        r.fail_upload = r.uploads + 1;
        CHECK_THROWS_AS(image.upload(renderer, 1, 1, pixel), std::runtime_error);
        CHECK(ui::texture_id_live(original));
        CHECK(ui::texture_id_removals() == before);
        image.upload(renderer, 1, 1, pixel);
        replacement = image.id();
        CHECK_FALSE(ui::texture_id_live(original));
        CHECK(ui::texture_id_live(replacement));
    }
    CHECK_FALSE(ui::texture_id_live(replacement));
    CHECK(ui::texture_id_removals() == before + 2);
    CHECK(r.freed_textures.size() == 2);
}

TEST_CASE("Portable renderer UI: a name plate's text reaches the module marked with its depth, and only its text") {
    Recorder r;
    r.features |= kDepthTestsPlates;
    auto renderer = r.open();
    REQUIRE(renderer.depth_tests_plates());
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {320, 240};
    io.DisplayFramebufferScale = {2, 2};
    ui::ImGuiRenderer overlay(renderer);
    ImGui::NewFrame();
    auto* list = ImGui::GetForegroundDrawList();
    auto layer = app::make_module_nameplates();
    REQUIRE(layer->tests_depth());
    layer->begin(render::FrameInfo{}, list, glm::vec4(10.0f, 20.0f, 300.0f, 200.0f), 1.0f, 1001.0f, 0.0);
    app::NameplateText plate;
    plate.pos = {100.0f, 50.0f};
    plate.depth = 42.0f;
    plate.name = "a gnoll";
    REQUIRE(layer->draw(plate));
    list->AddRectFilled({0, 0}, {8, 8}, IM_COL32_WHITE); // after the plate: an overlay as any
    app::NameplateText walls = plate;
    walls.through_walls = true; // never hidden by the scene: drawn plain
    REQUIRE(layer->draw(walls));
    ImGui::Render();
    std::vector<Draw> draws;
    overlay.append(*ImGui::GetDrawData(), draws);
    std::size_t marked = 0, plain = 0;
    for (const auto& d : draws) {
        CHECK(d.blend == Blend::Overlay);
        if (d.light[15] != kPlateSurface) {
            ++plain;
            CHECK(std::all_of(std::begin(d.light), std::end(d.light), [](float v) { return v == 0.0f; }));
            continue;
        }
        ++marked;
        // The view in framebuffer pixels, the reverse depth's terms, the plate's depth, the margin, the alpha behind.
        CHECK(d.light[0] == 20.0f);
        CHECK(d.light[1] == 40.0f);
        CHECK(d.light[2] == 600.0f);
        CHECK(d.light[3] == 400.0f);
        CHECK(d.light[4] == doctest::Approx(1.0f / 1000.0f));
        CHECK(d.light[5] == doctest::Approx(1001.0f / 1000.0f));
        CHECK(d.light[6] == 42.0f);
        CHECK(d.light[7] == 3.0f);
        CHECK(d.light[8] == 0.0f);
    }
    CHECK(marked >= 1); // the plate's text
    CHECK(plain >= 1);  // the rectangle and the plate seen through walls (one atlas, one clip: ImGui joins them)
    // The marked draws come first, then the rest: the mark ends at the plate's reset.
    const auto first_plain = std::find_if(draws.begin(), draws.end(), [](const Draw& d) { return d.light[15] != kPlateSurface; });
    CHECK(std::all_of(first_plain, draws.end(), [](const Draw& d) { return d.light[15] != kPlateSurface; }));
    REQUIRE(renderer.present(640, 480, draws, clear));
}

TEST_CASE("Portable renderer UI: a name plate's mark is known by its data when its callback is folded into the reset") {
    // MSVC's release link (/OPT:ICF) makes ui::plate_depth_callback and the reset callback, both empty, one function:
    // the mark then names the reset's address, and was taken for a reset.
    Recorder r;
    r.features |= kDepthTestsPlates;
    auto renderer = r.open();
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {320, 240};
    ui::ImGuiRenderer overlay(renderer);
    const ImDrawCallback reset = ImGui::GetPlatformIO().DrawCallback_ResetRenderState;
    REQUIRE(reset != nullptr);
    ImGui::NewFrame();
    auto* list = ImGui::GetForegroundDrawList();
    ui::PlateDepth mark;
    mark.light[6] = 42.0f;
    mark.light[15] = kPlateSurface;
    list->AddCallback(reset, &mark, sizeof(mark)); // the folded mark
    list->AddText({10, 10}, IM_COL32_WHITE, "a gnoll");
    list->AddCallback(reset, nullptr); // the reset itself, without data
    list->AddRectFilled({0, 0}, {8, 8}, IM_COL32_WHITE, 0.0f); // a draw of its own after the reset
    ImGui::Render();
    std::vector<Draw> draws;
    overlay.append(*ImGui::GetDrawData(), draws);
    REQUIRE(draws.size() >= 2);
    CHECK(draws.front().light[15] == kPlateSurface);
    CHECK(draws.front().light[6] == 42.0f);
    CHECK(draws.back().light[15] == 0.0f);
    // A mark's data is the plate's alone: a callback's other data is not one.
    ImDrawCmd other;
    other.UserCallback = reset;
    float light[17]{};
    other.UserCallbackData = light;
    other.UserCallbackDataSize = static_cast<int>(sizeof(light));
    CHECK(!ui::is_plate_depth(other));
    ImDrawCmd plate;
    plate.UserCallback = reset;
    plate.UserCallbackData = &mark;
    plate.UserCallbackDataSize = static_cast<int>(sizeof(mark));
    CHECK(ui::is_plate_depth(plate));
}

TEST_CASE("Portable renderer UI: stale images are skipped and registered alpha pages are updated and released") {
    Recorder r;
    auto renderer = r.open();
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {320, 240};
    io.DisplayFramebufferScale = {2, 2};
    ImTextureData page;
    page.Create(ImTextureFormat_Alpha8, 1, 1);
    page.Pixels[0] = 63;
    ImGui::RegisterUserTexture(&page);
    const Texture stale = renderer.texture(1, 1, pixel);
    renderer.release(stale);
    Texture newest;
    {
        ui::ImGuiRenderer overlay(renderer);
        ImGui::NewFrame();
        auto* list = ImGui::GetForegroundDrawList();
        list->AddImage(ImTextureRef(stale.id), {0, 0}, {5, 5});
        list->PushClipRect({10, 15}, {30, 45});
        list->AddImage(page.GetTexRef(), {0, 0}, {40, 50});
        list->PopClipRect();
        ImGui::Render();
        std::vector<Draw> draws;
        overlay.append(*ImGui::GetDrawData(), draws);
        REQUIRE(draws.size() == 1);
        CHECK(draws[0].blend == Blend::Overlay);
        CHECK(draws[0].texture.id == page.GetTexID());
        CHECK(draws[0].x == 20);
        CHECK(draws[0].y == 30);
        CHECK(draws[0].width == 40);
        CHECK(draws[0].height == 60);
        CHECK((r.texels == std::vector<std::uint8_t>{255, 255, 255, 63}));
        REQUIRE(renderer.present(640, 480, draws, clear));
        const Texture previous = draws[0].texture;
        page.Pixels[0] = 92;
        page.SetStatus(ImTextureStatus_WantUpdates);
        draws.clear();
        overlay.append(*ImGui::GetDrawData(), draws);
        REQUIRE(draws.size() == 1);
        CHECK_FALSE(renderer.has_texture(previous));
        newest = draws.front().texture;
        CHECK(renderer.has_texture(newest));
        CHECK((r.texels == std::vector<std::uint8_t>{255, 255, 255, 92}));
        REQUIRE(renderer.present(640, 480, draws, clear));
    }
    CHECK_FALSE(renderer.has_texture(newest));
    CHECK(page.GetTexID() == ImTextureID_Invalid);
    CHECK(page.BackendUserData == nullptr);
    ImGui::UnregisterUserTexture(&page);
}

TEST_CASE("Portable renderer UI: a focused text field keeps its draft and input through a device restart") {
    Recorder r;
    auto renderer = r.open();
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {640, 480};
    io.ConfigInputTrickleEventQueue = false;
    ui::ImGuiRenderer overlay(renderer);
    char draft[64]{};
    const auto frame = [&](bool focus) {
        ImGui::NewFrame();
        ImGui::SetNextWindowSize({320, 120});
        ImGui::Begin("Chat");
        if (focus) ImGui::SetKeyboardFocusHere();
        ImGui::InputText("##draft", draft, sizeof(draft));
        ImGui::End();
        ImGui::Render();
        std::vector<Draw> draws;
        overlay.append(*ImGui::GetDrawData(), draws);
        REQUIRE(renderer.present(640, 480, draws, clear));
    };
    frame(true);
    frame(false);
    io.AddInputCharactersUTF8("draft");
    frame(false);
    REQUIRE(std::string_view(draft) == "draft");
    renderer.restart(false);
    io.AddInputCharactersUTF8(" kept");
    frame(false);
    CHECK(io.WantTextInput);
    CHECK(std::string_view(draft) == "draft kept");
    CHECK_FALSE(r.commands.empty());
}

TEST_CASE("Portable renderer: what to let go and what to make ahead reach the module only as their bits name") {
    Recorder recorder;
    auto renderer = recorder.open();
    std::array draws{upload(renderer)};
    Effects fx{};
    const auto submit = [&] { return renderer.present(64, 64, draws, clear, {}, &fx); };
    fx.let_go = kLetGoSunAtlas | kLetGoWaterCopy;
    fx.warm = kWarmReflection | kWarmSunAtlas | kWarmLampShadows | kWarmZoneLight;
    fx.warm_shadow_size = 4096;
    REQUIRE(submit());
    fx.let_go = 4; // no such target
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    fx.let_go = 0;
    fx.warm = 16;
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    fx.warm = kWarmSunAtlas; // the atlas made ahead needs its size, at most the atlas's most
    fx.warm_shadow_size = 0;
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    fx.warm_shadow_size = 8192;
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    fx.warm = kWarmReflection; // the size only counts with the atlas
    REQUIRE(submit());
}

TEST_CASE("Portable renderer: kept cascades only for a module that keeps its atlas, and the atlas's epoch") {
    Recorder recorder;
    auto renderer = recorder.open();
    CHECK_FALSE(renderer.keeps_shadows());
    std::array draws{upload(renderer)};
    Effects fx{};
    fx.shadow_size = 128;
    fx.shadow_keep = 4;
    const auto submit = [&](render::Renderer& to) { return to.present(64, 64, draws, clear, {}, &fx); };
    CHECK_THROWS_AS(submit(renderer), std::invalid_argument); // the module clears its atlas each frame

    Recorder keeping;
    keeping.features |= kKeepsShadows;
    keeping.results = {Status::Ok, Status::Skip, Status::Ok, Status::Ok};
    auto kept = keeping.open();
    std::array more{upload(kept)};
    draws = more;
    REQUIRE(kept.keeps_shadows());
    const auto made = kept.shadow_epoch();
    REQUIRE(submit(kept));
    CHECK(kept.shadow_epoch() == made); // drawn: the atlas holds what was planned
    CHECK_FALSE(submit(kept));
    const auto skipped = kept.shadow_epoch();
    CHECK(skipped != made); // a frame not drawn
    fx.shadow_keep = 16;
    CHECK_THROWS_AS(submit(kept), std::invalid_argument);
    CHECK(kept.shadow_epoch() != skipped);
    fx.shadow_keep = 15;
    fx.shadow_size = 0;
    CHECK_THROWS_AS(submit(kept), std::invalid_argument);
    fx.shadow_size = 128;
    const auto before = kept.shadow_epoch();
    REQUIRE(submit(kept));
    CHECK(kept.shadow_epoch() == before);
    kept.restart(false);
    CHECK(kept.shadow_epoch() != before); // a new device
}

TEST_CASE("Portable effects: the far cascades kept between frames when asked, with their quarters' views") {
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    render::PortableZone scene(renderer, zone);
    render::FlyCamera camera;
    camera.position = {3, 4, 5};
    render::SceneOptions options;
    options.shadow_size = 2048;
    render::SceneLighting light;
    light.light = glm::vec4(1.0f);
    light.to_light = glm::vec4(glm::normalize(glm::vec3(0.3f, 0.2f, 1.0f)), 0.0f);
    const auto projection = render::scene_projection(camera, 640, 360, 1200);
    std::vector<Draw> draws(1);
    draws[0].light[15] = 4; // a posed instance: a caster in every cascade
    draws[0].vertices.id = 1;
    render::PortableEffects passes;
    const auto compose = [&] {
        auto list = draws;
        return passes.compose(list, scene, 0, camera, projection, 640, 360, 0, options, light, {}, {}, 0);
    };
    const auto rows = [](const Effects& fx, std::uint32_t c) {
        return std::vector<float>(&fx.data[52 + c * 3][0], &fx.data[52 + c * 3][0] + 12);
    };
    // Off until asked: every cascade every frame.
    CHECK(compose()->shadow_keep == 0);
    CHECK(compose()->shadow_keep == 0);
    CHECK(passes.shadow_views().size() == 4);

    passes.keep_shadows(true, 7);
    const auto* fx = compose(); // turned on: all drawn afresh
    CHECK(fx->shadow_keep == 0);
    CHECK(passes.shadow_views().size() == 4);
    std::array<std::vector<float>, 4> drawn_rows;
    for (std::uint32_t c = 0; c < 4; ++c) drawn_rows[c] = rows(*fx, c);
    std::array<std::uint32_t, 4> kept_for{};
    std::uint32_t kept_any = 0;
    for (int frame = 0; frame < 8; ++frame) {
        fx = compose();
        CHECK((fx->shadow_keep & 3u) == 0); // the near cascades every frame
        CHECK(fx->shadow_size == 4096);
        CHECK(passes.shadow_views().size() == 4u - static_cast<std::size_t>(std::popcount(fx->shadow_keep)));
        kept_any |= fx->shadow_keep;
        for (const auto& view : passes.shadow_views()) CHECK((fx->shadow_keep & (1u << view.cascade)) == 0u);
        for (std::uint32_t c = 0; c < 4; ++c) {
            if (fx->shadow_keep & (1u << c)) {
                CHECK(rows(*fx, c) == drawn_rows[c]); // the kept quarter's view, as it was drawn
                CHECK(++kept_for[c] < render::kShadowCascadeInterval[c]);
            } else {
                drawn_rows[c] = rows(*fx, c);
                kept_for[c] = 0;
            }
        }
    }
    CHECK(kept_any == 12u); // each far cascade kept on some frames
    // What the atlas shows changed (a device made again, a frame not drawn): every cascade drawn afresh.
    passes.keep_shadows(true, 8);
    CHECK(compose()->shadow_keep == 0);
    CHECK(compose()->shadow_keep != 0);
    // The camera moved past what a kept map covers.
    camera.position += glm::vec3(900.0f, 0.0f, 0.0f);
    CHECK(compose()->shadow_keep == 0);
    // A frame without the atlas: the next draws them all.
    light.light = glm::vec4(0.0f);
    fx = compose();
    CHECK(fx->shadow_keep == 0);
    CHECK(fx->shadow_size == 0);
    light.light = glm::vec4(1.0f);
    CHECK(compose()->shadow_keep == 0);
    passes.keep_shadows(false, 8);
    CHECK(compose()->shadow_keep == 0);
    CHECK(passes.shadow_views().size() == 4);
}

TEST_CASE("Portable effects: a kept cascade is drawn again when what stands in it moves or changes, as Vulkan's") {
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    render::PortableZone scene(renderer, zone);
    render::FlyCamera camera;
    camera.position = {3, 4, 5};
    render::SceneOptions options;
    options.shadow_size = 2048;
    render::SceneLighting light;
    light.light = glm::vec4(1.0f);
    light.to_light = glm::vec4(glm::normalize(glm::vec3(0.3f, 0.2f, 1.0f)), 0.0f);
    const auto projection = render::scene_projection(camera, 640, 360, 1200);
    std::vector<Draw> draws;
    std::size_t first_instance = 0;
    render::PortableEffects passes;
    // The characters' and the zone's casters ask for the atlas (rhi::Actors, rhi::Zone); no draw casts.
    const auto keep = [&] {
        auto list = draws;
        return passes.compose(list, scene, first_instance, camera, projection, 640, 360, 0, options, light, {}, {}, 0,
                              {}, true)
            ->shadow_keep;
    };
    // What stands in every kept view.
    render::ShadowCasters stands{render::ShadowMotion::None, 1};
    int asked = 0;
    passes.keep_shadows(true, 7, [&](const render::Frustum&) {
        ++asked;
        return stands;
    });
    const auto settle = [&](int frames) {
        for (int i = 0; i < frames; ++i) keep();
    };
    CHECK(keep() == 0); // all drawn afresh
    CHECK(asked > 0);   // what each map was drawn with
    // Nothing moves: the near cascades are kept too, with room in their scissors.
    settle(4);
    CHECK(keep() == 15u);
    CHECK(keep() == 15u);
    // Only plants sway in it: the nearest on its turns (kShadowSwayInterval), not every frame, as with Vulkan.
    stands.motion = render::ShadowMotion::Sway;
    int near_kept = 0, near_drawn = 0;
    for (int i = 0; i < 8; ++i) ++((keep() & 1u) ? near_kept : near_drawn);
    CHECK(near_kept > 0);
    CHECK(near_drawn > 0);
    stands.motion = render::ShadowMotion::None;
    settle(16);
    CHECK(keep() == 15u);
    // A character walks in it: the near ones every frame, the far ones on their turns.
    stands.motion = render::ShadowMotion::Busy;
    for (int i = 0; i < 8; ++i) CHECK((keep() & 3u) == 0u);
    // It stopped: drawn once more, then kept again.
    stands.motion = render::ShadowMotion::None;
    CHECK((keep() & 3u) == 0u);
    settle(4);
    CHECK(keep() == 15u);
    // An object in it moved: drawn, then busy while it settles (kShadowSettleFrames), then kept again.
    stands.still = 2;
    CHECK(keep() == 0u);
    for (std::uint32_t i = 0; i + 2 < render::kShadowSettleFrames; ++i) CHECK((keep() & 3u) == 0u);
    settle(8);
    CHECK(keep() == 15u);
    // An animated cut-out's next frame (PortableZone::set_shadow_time): all drawn afresh.
    passes.redraw_shadows();
    CHECK(keep() == 0u);
    settle(4);
    CHECK(keep() == 15u);
    // A posed instance among the draws, whose bounds compose does not know: every cascade busy.
    draws.resize(1);
    draws[0].light[15] = 4;
    draws[0].vertices.id = 1;
    first_instance = 0;
    for (int i = 0; i < 4; ++i) CHECK((keep() & 3u) == 0u);
    // Past the posed instances (the zone's draws), it is not one.
    first_instance = 1;
    settle(4);
    CHECK(keep() == 15u);
}

TEST_CASE("Portable renderer: the module is lent the frame's workers, each job run once") {
    Recorder recorder;
    auto renderer = recorder.open();
    std::array draws{upload(renderer)};
    REQUIRE(renderer.present(64, 64, draws, clear));
    CHECK_FALSE(recorder.parallel); // no pool: the module records on one thread
    CHECK(recorder.parallel_lanes == 1);
    {
        core::WorkerPool pool(2);
        core::set_workers(&pool);
        REQUIRE(renderer.present(64, 64, draws, clear));
        core::set_workers(nullptr);
        REQUIRE(recorder.parallel);
        CHECK(recorder.parallel_lanes == 3);
        core::set_workers(&pool);
        std::array<std::atomic<int>, 40> runs{};
        recorder.parallel(
            recorder.parallel_context, 40,
            [](void* data, std::uint32_t i) { ++(*static_cast<std::array<std::atomic<int>, 40>*>(data))[i]; }, &runs);
        core::set_workers(nullptr);
        for (const auto& run : runs) CHECK(run.load() == 1);
    }
}

TEST_CASE("Portable renderer: the module's timings and the host's checks reach the frame sections") {
    Recorder recorder;
    auto renderer = recorder.open();
    std::array draws{upload(renderer)};
    (void)core::frame_sections::take();
    REQUIRE(renderer.present(64, 64, draws, clear));
    const auto sections = core::frame_sections::take();
    const auto find = [&](std::string_view name) -> const core::frame_sections::Entry* {
        for (const auto& e : sections)
            if (name == e.first) return &e;
        return nullptr;
    };
    REQUIRE(find("module record"));
    CHECK(find("module record")->second == 2.5f);
    CHECK(find("module wait for GPU"));
    CHECK(find("module prepare"));
    CHECK(find("module execute and present"));
    REQUIRE(find("renderer checks"));
    CHECK(find("renderer checks")->second >= 0.0f);
}

TEST_CASE("Portable renderer: the kept HUD reaches a module that caches it, reused only while it is good") {
    Recorder plain;
    auto without = plain.open();
    CHECK_FALSE(without.caches_hud());
    std::array plain_draws{upload(without)};
    plain_draws[0].blend = Blend::Overlay;
    CHECK_THROWS_AS(without.present(64, 64, plain_draws, clear, {}, nullptr, nullptr, nullptr, nullptr, nullptr,
                                    nullptr, nullptr, {kHudRepaint, 0, 1}),
                    std::invalid_argument);

    Recorder recorder;
    recorder.features |= kCachesHud;
    auto renderer = recorder.open();
    REQUIRE(renderer.caches_hud());
    CHECK_FALSE(renderer.hud_cache_valid());
    std::array draws{upload(renderer), upload(renderer), upload(renderer)};
    for (auto& d : draws) d.blend = Blend::Overlay; // the world's live overlay, the HUD, the live foreground
    const auto submit = [&](Hud hud, std::uint32_t width = 64) {
        return renderer.present(width, 64, draws, clear, {}, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                nullptr, hud);
    };
    // Reused before anything was painted: no HUD this frame.
    REQUIRE(submit({kHudReuse, 1, 0}));
    CHECK(recorder.hud.mode == kHudDirect);
    REQUIRE(submit({kHudRepaint, 1, 1}));
    CHECK(recorder.hud.mode == kHudRepaint);
    CHECK(recorder.hud.first == 1);
    CHECK(recorder.hud.count == 1);
    CHECK(renderer.hud_cache_valid());
    REQUIRE(submit({kHudReuse, 1, 0}));
    CHECK(recorder.hud.mode == kHudReuse);
    // Another size: what was kept no longer fits.
    REQUIRE(submit({kHudReuse, 1, 0}, 48));
    CHECK(recorder.hud.mode == kHudDirect);
    CHECK_FALSE(renderer.hud_cache_valid());
    REQUIRE(submit({kHudRepaint, 1, 1}));
    renderer.invalidate_hud_cache();
    CHECK_FALSE(renderer.hud_cache_valid());
    REQUIRE(submit({kHudRepaint, 1, 1}));
    renderer.restart(false); // a new device keeps nothing
    CHECK_FALSE(renderer.hud_cache_valid());
    // The HUD's draws must be overlays, and so must every draw after them; a reuse brings none.
    const auto refused = [&](Hud hud) { CHECK_THROWS_AS(submit(hud), std::invalid_argument); };
    refused({kHudRepaint, 2, 2});
    refused({kHudReuse, 1, 1});
    refused({3, 1, 0});
    draws[2].blend = Blend::Alpha;
    refused({kHudRepaint, 1, 1});
}

TEST_CASE("Portable renderer: the module's presents since the last take, as an overlay counts them") {
    Recorder recorder;
    auto renderer = recorder.open();
    std::array draws{upload(renderer)};
    REQUIRE(renderer.present(64, 64, draws, clear)); // the first present has no interval
    CHECK(renderer.take_present_stats().presents == 0);
    recorder.present_interval = 6.94f;
    recorder.present_refreshes = 1.0f;
    REQUIRE(renderer.present(64, 64, draws, clear));
    recorder.present_interval = 14.0f;
    recorder.present_refreshes = 2.0f; // held for a second refresh
    REQUIRE(renderer.present(64, 64, draws, clear));
    const auto stats = renderer.take_present_stats();
    CHECK(stats.presents == 2);
    CHECK(stats.intervals[69] == 1);
    CHECK(stats.intervals[140] == 1);
    CHECK(stats.slowest_ms == 14.0f);
    CHECK(stats.held == 1);
    CHECK(stats.most_refreshes == 2.0f);
    REQUIRE(stats.slow_count == 2); // the slowest first, each with its submit's times
    CHECK(stats.slowest[0].interval == 14.0f);
    CHECK(stats.slowest[0].record == 2.5f);
    CHECK(stats.slowest[0].refreshes == 2.0f);
    CHECK(stats.slowest[1].interval == 6.94f);
    CHECK(renderer.take_present_stats().presents == 0); // counted again from here
}

TEST_CASE("Portable renderer: the frame's latency waited for where the module offers it") {
    Recorder plain;
    auto without = plain.open();
    without.wait_frame(); // nothing to wait for
    Recorder recorder;
    recorder.waits_for_frames = true;
    auto renderer = recorder.open();
    renderer.wait_frame();
    renderer.wait_frame();
    CHECK(recorder.frame_waits == 2);
}

TEST_CASE("Portable renderer: a released handle stays refused after its slot is reused") {
    Recorder recorder;
    auto renderer = recorder.open();
    const auto first = renderer.texture(1, 1, pixel);
    REQUIRE(renderer.has_texture(first));
    renderer.release(first);
    CHECK_FALSE(renderer.has_texture(first));
    const auto second = renderer.texture(1, 1, pixel); // takes the freed slot
    CHECK(second.id != first.id);
    CHECK(renderer.has_texture(second));
    CHECK_FALSE(renderer.has_texture(first));
    CHECK_FALSE(renderer.has_texture({0}));
    CHECK_FALSE(renderer.has_texture({999999}));
    std::array draws{upload(renderer)};
    draws[0].texture = first;
    CHECK_THROWS_AS(renderer.present(64, 64, draws, clear), std::logic_error);
}

TEST_CASE("Portable renderer: pass ranges, caster types and trailing overlays are validated") {
    Recorder recorder;
    auto renderer = recorder.open();
    std::array draws{upload(renderer), upload(renderer)};
    Effects fx{};
    const auto submit = [&] { return renderer.present(64, 64, draws, clear, {}, &fx); };
    fx.shadow_count = 1;
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    fx.shadow_size = 8192;
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    fx.shadow_size = 128;
    fx.reflection_count = std::numeric_limits<std::uint32_t>::max();
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    fx.reflection_count = 1;
    draws[1].blend = Blend::Overlay;
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    fx.reflection_count = 0;
    draws[0].blend = Blend::Alpha;
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    draws[0].blend = Blend::Cutout;
    REQUIRE(submit());
    fx.shadow_count = 0;
    std::swap(draws[0], draws[1]);
    CHECK_THROWS_AS(submit(), std::invalid_argument);
}

TEST_CASE("Portable renderer zone: post settings, reverse depth, transient zone effects and temporal AO") {
    static_assert(offsetof(PostParams, zone_effects) == 112 && offsetof(PostParams, ao) == 128);
    static_assert(offsetof(PostParams, horizons) == 144);
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    render::PortableZone scene(renderer, zone);
    render::FlyCamera camera;
    camera.pitch = 0.25f;
    camera.near_plane = 0.5f;
    render::PortableEffects passes;
    render::SceneOptions options;
    options.shadow_size = 0;
    options.upscaler = render::Upscaler::Taa;
    options.quality.horizons = options.quality.indirect = options.quality.world_light = true;
    options.exposure = 1.0f;
    options.tonemap = render::Tonemap::AgX;
    options.brightness = 0.15f;
    options.contrast = 1.1f;
    options.gamma = 1.2f;
    options.bloom = 0.75f;
    const render::ColorGrade grade{{0.95f, 1.1f, 1.0f}, 1.2f};
    render::PortableSkyFrame frame;
    frame.far_plane = 2400;
    frame.shafts = true;
    render::Daylight day;
    day.to_sun = camera.forward();
    day.light = {2, 3, 4};
    render::SceneLighting lighting{};
    const auto projection = render::scene_projection(camera, 640, 360, frame.far_plane);
    auto build = [&] {
        std::vector<Draw> draws;
        return passes.compose(draws, scene, 0, camera, projection, 640, 360, 0, options,
                              lighting, grade, day, 0.25f, frame)->post;
    };
    passes.set_zone_post_effects({1.0f, 0.0f, 0.25f, 0.5f, 1.0f, 0.75f}, 0x123456u);
    auto p = build();
    CHECK(p.flags == (render::kPostEncodeOutput | render::kPostDither | render::kPostAo | render::kPostAoHalf |
                      render::kPostLightingPlus | render::kPostBlur));
    CHECK(p.horizons == 1);
    CHECK(p.exposure == 2.0f);
    CHECK(p.tonemap == static_cast<std::uint32_t>(render::Tonemap::AgX));
    CHECK(p.depth[1] / (1.0f + p.depth[0]) == doctest::Approx(camera.near_plane));
    CHECK(p.depth[1] / p.depth[0] == doctest::Approx(frame.far_plane));
    CHECK(p.depth[2] == 0.0f); // unused: the scene's alpha says what the AO darkens
    CHECK(p.depth[3] == frame.far_plane);
    const auto ao = camera.ao_view(640, 360, frame.far_plane);
    // No haze: the AO has faded out at 1200, short of the far plane (2400).
    CHECK(glm::make_vec4(p.ao) == glm::vec4(ao.tan_half_x, ao.tan_half_y, ao.radius, 1200.0f));
    CHECK(glm::make_vec4(p.offset) == glm::vec4(0, 0, ao.tan_half_x, ao.tan_half_y));
    CHECK(glm::make_vec4(p.mood) == glm::vec4(grade.tint, grade.saturation));
    CHECK(glm::make_vec4(p.grade) == glm::vec4(options.brightness, options.contrast, options.gamma, 0.25f));
    CHECK(p.zone_effects[0] == 0xff804000u);
    CHECK(p.zone_effects[1] == 191);
    CHECK(p.zone_effects[2] == 0x123456u);
    CHECK(p.zone_effects[3] == 255);
    CHECK(p.sun[0] == doctest::Approx(0.5f));
    CHECK(p.sun[1] == doctest::Approx(0.5f));
    CHECK(p.sun[2] == doctest::Approx(0.75f));
    CHECK(p.sun[3] == 1.0f);
    CHECK(glm::make_vec3(p.sun_color) == day.light * 0.35f);
    // The contact shadows' sun, in view space.
    CHECK(p.sun_color[3] > 0.0f);
    CHECK(p.sun_color[3] == render::pack_contact_sun(glm::mat3(camera.view()) * day.to_sun));
    lighting.haze.x = 1.0f / 800.0f;
    CHECK(build().ao[3] == doctest::Approx(800.0f)); // the haze ends the fade first
    lighting.haze.x = 0.0f;
    options.quality.indirect = false;
    CHECK(build().sun_color[3] == 0.0f);
    options.quality.indirect = true;
    frame.shafts = false; // no sky
    CHECK(build().sun_color[3] == 0.0f);
    frame.shafts = true;
    day.light = {0, 0, 0}; // neither sun nor moon
    CHECK(build().sun_color[3] == 0.0f);
    day.light = {2, 3, 4};
    options.quality = {};
    options.ao_half = options.color_grade = options.distance_blur = false;
    options.upscaler = render::Upscaler::Fsr1;
    options.ao_test.term = true;
    frame.shafts = false;
    p = build();
    CHECK(p.flags == (render::kPostEncodeOutput | render::kPostAo | render::kPostAoTerm));
    CHECK(p.horizons == 0);
    CHECK(p.grade[3] == doctest::Approx(0.06f));
    for (auto value : p.zone_effects) CHECK(value == 0);
    CHECK(glm::make_vec4(p.mood) == glm::vec4(1));
    CHECK(glm::make_vec4(p.sun) == glm::vec4(0));
    options.ambient_occlusion = options.ao_test.term = options.dither = false;
    CHECK(build().flags == render::kPostEncodeOutput);
    frame.far_plane = 0;
    CHECK(build().depth[3] == 0);
}

TEST_CASE("Portable renderer zone: atmosphere uses the native sky rays, star rotation and skyline") {
    static_assert(offsetof(CloudParams, extent) == 208 && offsetof(CloudParams, atmosphere) == 224);
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    render::PortableZone scene(renderer, zone);
    render::FlyCamera camera;
    camera.position = {140, -110, 23};
    camera.yaw = 0.73f;
    camera.pitch = -0.2f;
    render::PortableEffects passes;
    render::SceneOptions options;
    options.shadow_size = 0;
    render::SceneLighting light;
    light.haze_color = {0.27f, 0.32f, 0.45f, 0.0f};
    render::HorizonSkyline rings;
    rings.center = {40, -60, 21};
    rings.radius = 1000;
    rings.samples.front() = {0.1f, 0.15f, 0.4f, 0.3f};
    rings.samples.back() = {0.3f, 0.04f, 0.23f, 0.17f};
    render::PortableSkyFrame frame{2, false, 17.25f, 0.35f, 0.22f, 1800.0f, 1600.0f, &rings};
    constexpr float storm = 0.3f;
    auto day = render::daylight(frame.hour, true, 0.2f, 0.4f);
    render::apply_storm(day, storm);
    const auto projection = render::scene_projection(camera, 1280, 720, frame.far_plane);
    const auto compose = [&] {
        std::vector<Draw> draws(1);
        draws[0].light[15] = 7;
        return passes.compose(draws, scene, 0, camera, projection, 1280, 720, 1028.5, options, light,
                              {}, day, storm, frame);
    };
    const auto* fx = compose();
    const auto& c = fx->clouds;
    CHECK(c.extent[0] == 0);
    CHECK(c.extent[1] == 0);
    CHECK(c.atmosphere[0][3] == 2.5f);
    CHECK(glm::make_vec3(c.atmosphere[0]) == day.to_sun);
    CHECK(c.atmosphere[1][0] == 4.5f);
    const float heading = assets::sky_sweep_heading(frame.hour) + 256;
    CHECK(c.atmosphere[1][1] == doctest::Approx(-heading * 2.0f * std::numbers::pi_v<float> / 512.0f));
    CHECK(c.atmosphere[1][2] == storm);
    CHECK(c.atmosphere[1][3] == frame.flash);
    CHECK(glm::make_vec3(c.atmosphere[2]) == glm::vec3(light.haze_color));
    CHECK(c.atmosphere[2][3] == doctest::Approx(1.35f));
    CHECK(glm::make_vec3(c.atmosphere[3]) == day.to_moon);
    CHECK(c.atmosphere[3][3] == day.blood_moon);
    const auto inverse = glm::make_mat4(c.inverse_view_proj);
    auto ray = [&](float y) {
        const auto near_clip = inverse * glm::vec4(0, y, 1, 1);
        const auto far_clip = inverse * glm::vec4(0, y, 0, 1);
        return glm::normalize(glm::vec3(far_clip / far_clip.w - near_clip / near_clip.w));
    };
    CHECK(glm::distance(ray(0), camera.forward()) < 0.0001f);
    CHECK(ray(1).z > ray(0).z);
    REQUIRE(fx->skyline);
    const auto* activity = fx->skyline + 18 * 4;
    const float cycle = 4.5f * 2.0f * std::numbers::pi_v<float> / 1024.0f;
    CHECK(activity[0] == doctest::Approx(std::cos(cycle * 8)));
    CHECK(activity[2] == doctest::Approx(0.28f * std::sin(cycle * 3)));
    CHECK(activity[3] == storm * render::horizon_visibility(rings, camera.position, frame.haze_length, 0));
    const auto* eye = fx->skyline + 19 * 4;
    CHECK(glm::make_vec3(eye) == (camera.position - rings.center) / rings.radius);
    CHECK(eye[3] == render::horizon_visibility(rings, camera.position, frame.haze_length, storm));
    CHECK(glm::make_vec4(fx->skyline + 20 * 4) == rings.samples.front());
    CHECK(glm::make_vec4(fx->skyline + 787 * 4) == rings.samples.back());
    frame.skyline = nullptr;
    frame.index = 4;
    fx = compose();
    CHECK(fx->skyline == nullptr);
    CHECK(fx->clouds.atmosphere[0][3] == 1.0f);
    for (int index : {0, 3}) {
        frame.index = index;
        frame.volumetric_clouds = true;
        fx = compose();
        CHECK(fx->clouds.atmosphere[0][3] == 0);
        CHECK(fx->clouds.extent[0] == 0);
    }
    // The clouds marched only where sky shows (extent's w), as Vulkan's render::cloud_mask_usable has it: over the
    // depth pre-pass, with one sample, no cloud shadow map on the ground, and not from the isometric camera.
    frame.index = 1;
    options.depth_prepass = true;
    options.msaa = 1;
    options.quality.atmosphere = false;
    fx = compose();
    REQUIRE(fx->clouds.extent[0] > 0);
    CHECK(fx->clouds.extent[2] == 0);
    CHECK(fx->clouds.extent[3] == 1);
    options.quality.atmosphere = true; // the cloud shadow map, which the zone reads during its pre-pass
    CHECK(compose()->clouds.extent[3] == 0);
    options.quality.atmosphere = false;
    options.msaa = 4;
    CHECK(compose()->clouds.extent[3] == 0);
    options.msaa = 1;
    options.depth_prepass = false;
    CHECK(compose()->clouds.extent[3] == 0);
    options.depth_prepass = true;
    passes.set_cloud_mask(false); // the isometric camera
    CHECK(compose()->clouds.extent[3] == 0);
    passes.set_cloud_mask(true);
    CHECK(compose()->clouds.extent[3] == 1);
}

TEST_CASE("Portable renderer zone: a crowd's opaque batches are one draw in each shadow cascade") {
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    render::PortableZone scene(renderer, zone);
    render::FlyCamera camera;
    render::PortableEffects passes;
    render::SceneOptions options;
    options.shadow_size = 1024;
    const auto day = render::daylight(12.0f, true);
    render::SceneLighting light;
    light.to_light = glm::vec4(day.to_light, 0.0f);
    light.light = glm::vec4(day.light, 0.0f);
    const auto projection = render::scene_projection(camera, 1280, 720, 2000.0f);
    const auto batch = [](std::uint32_t first, std::uint32_t count, std::uint64_t texture, Blend blend) {
        Draw d{};
        d.vertices.id = 1;
        d.indices.id = 2;
        d.texture.id = texture;
        d.first_index = first;
        d.index_count = count;
        d.blend = blend;
        d.light[15] = 4.0f;
        return d;
    };
    const auto shadows = [&](std::vector<Draw> draws) {
        const auto* fx = passes.compose(draws, scene, 0, camera, projection, 1280, 720, 0, options, light, {}, day, 0,
                                        render::PortableSkyFrame{1, false, 12.0f, 0, 0, 2000});
        REQUIRE(fx->shadow_count > 0);
        draws.resize(fx->shadow_count); // compose puts the passes before the scene
        return draws;
    };
    // Three opaque batches in a row, then two cutouts, which each need their picture: three draws a cascade.
    const std::vector<Draw> crowd{batch(0, 30, 3, Blend::Opaque), batch(30, 60, 4, Blend::Opaque),
                                  batch(90, 9, 5, Blend::Opaque), batch(99, 6, 6, Blend::Cutout),
                                  batch(105, 3, 7, Blend::Cutout)};
    auto drawn = shadows(crowd);
    REQUIRE(drawn.size() % 3 == 0);
    for (std::size_t i = 0; i < drawn.size(); i += 3) {
        CHECK(drawn[i].first_index == 0);
        CHECK(drawn[i].index_count == 99);
        CHECK(drawn[i + 1].index_count == 6);
        CHECK(drawn[i + 2].index_count == 3);
    }
    const auto cascades = drawn.size() / 3;
    // Not joined: a gap between them, another vertex buffer, another first vertex.
    auto apart = std::vector<Draw>{batch(0, 30, 3, Blend::Opaque), batch(33, 60, 4, Blend::Opaque)};
    CHECK(shadows(apart).size() == 2 * cascades);
    apart[1].first_index = 30;
    CHECK(shadows(apart).size() == cascades);
    apart[1].vertices.id = 9;
    CHECK(shadows(apart).size() == 2 * cascades);
    apart[1].vertices.id = 1;
    apart[1].vertex_offset = 12;
    CHECK(shadows(apart).size() == 2 * cascades);
}

TEST_CASE("Portable renderer zone: cloud cover, scaled targets, wind and history independent of temporal AA") {
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    render::PortableZone scene(renderer, zone), other(renderer, zone);
    render::FlyCamera camera;
    render::PortableEffects passes;
    render::SceneOptions options;
    options.shadow_size = 0;
    options.render_scale = 0.625f;
    options.upscaler = render::Upscaler::Fsr1;
    render::PortableSkyFrame frame{1, true, 15.0f, 0, 0, 2000};
    auto day = render::daylight(frame.hour, true);
    float storm = 0;
    auto compose = [&](render::PortableZone& target, double seconds) {
        const auto projection = render::scene_projection(camera, 1281, 719, frame.far_plane);
        std::vector<Draw> draws(1);
        draws[0].light[15] = 7;
        return passes.compose(draws, target, 0, camera, projection, 1281, 719, seconds, options, {},
                              {}, day, storm, frame)->clouds;
    };
    auto c = compose(scene, 4096.5);
    CHECK(c.extent[0] == 401); // 1281 * 0.625 rounds to 801, then half rounded up.
    CHECK(c.extent[1] == 225);
    CHECK(c.extent[2] == 0);
    CHECK(c.params[2] == 0.5f);
    CHECK(c.params[3] == 0);
    CHECK(c.ambient[3] == render::cloud_cover(1, storm).coverage);
    CHECK(glm::make_vec3(c.to_light) == day.to_light);
    CHECK(glm::make_vec3(c.light) == day.light);
    CHECK(glm::make_vec3(c.ambient) == day.sky);
    CHECK(glm::make_vec4(c.wind) == glm::vec4(0, 0, 0, 1));
    options.quality.atmosphere = true;
    c = compose(scene, 4096.75);
    CHECK(c.extent[2] == 128);
    const auto step = render::cloud_wind_step(0.25f, storm);
    CHECK(glm::make_vec2(c.wind) == glm::mod(step, glm::vec2(600.0f)));
    CHECK(c.wind[2] == 3);
    const auto last = camera.projection(1281, 719, frame.far_plane) * glm::mat4(glm::mat3(camera.view()));
    camera.yaw += 0.02f;
    c = compose(scene, 4097.0);
    CHECK(c.wind[2] == 1);
    CHECK(c.wind[3] == 0);
    CHECK(glm::make_mat4(c.last_view_proj) == last);
    c = compose(scene, 4097.25);
    CHECK(c.wind[2] == 2);
    CHECK(c.wind[3] == 0);
    storm = 1;
    render::apply_storm(day, storm);
    c = compose(scene, 4097.5);
    CHECK(c.wind[3] == 1);
    const auto cover = render::cloud_cover(1, storm);
    CHECK(c.light[3] == cover.darkness);
    CHECK(c.ambient[3] == cover.coverage);
    CHECK(c.params[0] == cover.density);
    CHECK(c.params[1] == cover.type);
    CHECK(c.params[3] == 4);
    CHECK(compose(scene, 4097.75).wind[3] == 0);
    camera.yaw += 2.0f;
    CHECK(compose(scene, 4098.0).wind[3] == 1);
    options.render_scale = 1.0f;
    c = compose(scene, 4098.25);
    CHECK(c.wind[3] == 1);
    CHECK(c.extent[0] == 641);
    CHECK(c.extent[1] == 360);
    CHECK(glm::make_vec4(compose(other, 4098.5).wind) == glm::vec4(0, 0, 0, 1));
    frame.volumetric_clouds = false;
    CHECK(compose(other, 4098.75).extent[0] == 0);
    frame.volumetric_clouds = true;
    CHECK(glm::make_vec4(compose(other, 4099.0).wind) == glm::vec4(0, 0, 0, 1));
}

TEST_CASE("Portable renderer zone: independent water and shadow passes reset on a settings change") {
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    zone.terrain.push_back(panel(0.25f));
    zone.terrain.push_back(panel(0.50f));
    zone.terrain.back().materials.front().eqg_shader = assets::EqgShader::Water;
    render::PortableZone scene(renderer, zone);
    render::FlyCamera camera;
    camera.position = {0.0f, 0.0f, 1.0f};
    const glm::mat4 vp(1.0f);
    REQUIRE(scene.water_height(vp, camera.position) == 0.5f);
    CHECK_FALSE(scene.water_height(vp, {0, 0, 0}));
    std::vector<Draw> draws;
    render::PortableEffects passes;
    render::SceneOptions options;
    options.shadow_size = 8192;
    options.quality.reflections = true;
    options.exposure = 1.0f;
    render::SceneLighting light;
    light.light = glm::vec4(1.0f);
    light.params.y = 40;
    const auto build = [&] {
        draws.clear();
        scene.append(draws, vp, camera.position, 0, render::ScenePass::Lit);
        const auto first = draws.size();
        auto& actor = draws.emplace_back(upload(renderer));
        actor.light[15] = 4;
        return passes.compose(draws, scene, first, camera, vp * glm::inverse(camera.view()), 640, 360, 0,
                              options, light, {}, {}, 0);
    };
    const auto* fx = build();
    REQUIRE(fx->shadow_count >= 5); // Actor in all four cascades, plus visible terrain.
    REQUIRE(draws.size() == fx->shadow_count + 5);
    std::array<unsigned, 4> actors{};
    for (std::size_t i = 0; i < fx->shadow_count; ++i) {
        const auto& d = draws[i];
        REQUIRE(d.x < 4096);
        REQUIRE(d.y < 4096);
        const auto x = d.x / 2048, y = d.y / 2048;
        CHECK(d.width > 0);
        CHECK(d.height > 0);
        CHECK(d.x + d.width <= (x + 1) * 2048);
        CHECK(d.y + d.height <= (y + 1) * 2048);
        if (d.light[15] == 4) {
            const auto c = x + 2 * y;
            ++actors[c];
            CHECK(d.transform[12] == doctest::Approx((fx->data[52 + c * 3][3] + (x ? 1 : -1)) * 0.5f));
            CHECK(d.transform[13] == doctest::Approx((fx->data[53 + c * 3][3] + (y ? -1 : 1)) * 0.5f));
        }
    }
    for (auto count : actors) CHECK(count == 1);
    for (int i = 1; i < 4; ++i) {
        CHECK(fx->data[10][i - 1] < fx->data[10][i]);
        CHECK(fx->data[11][i - 1] < fx->data[11][i]);
    }
    REQUIRE(fx->reflection_count == 2);
    CHECK(fx->shadow_size == 4096);
    CHECK(fx->data[6][1] == 1);
    CHECK(fx->data[7][2] == 2);
    CHECK(fx->data[9][0] == 13);
    const auto mirror = fx->shadow_count;
    CHECK(draws[0].light[15] == 2);
    CHECK(draws[mirror].light[15] == 18);
    CHECK(draws[mirror + 1].light[15] == 20);
    CHECK(draws[mirror + 1].transform[10] == -1);
    CHECK(draws[mirror + 1].transform[14] == 1);
    CHECK(renderer.present(640, 360, draws, clear, {}, fx));
    options.quality.reflections = false;
    options.shadow_size = 0;
    fx = build();
    CHECK(fx->shadow_count == 0);
    CHECK(fx->reflection_count == 0);
    CHECK(fx->data[6][1] == 0);
    CHECK(fx->data[1][3] == 0);
    CHECK(draws.size() == 3);
    options.msaa = 1;
    options.smaa = render::SmaaPreset::Ultra;
    CHECK(build()->smaa == 4);
    options.upscaler = render::Upscaler::Taa;
    options.render_scale = 0.67f;
    fx = build();
    CHECK(fx->temporal == 1);
    CHECK(fx->render_scale == 0.67f);
    // The shaders' screen terms take the scene's size as the module rounds it (d3d12 post_plan), not the window's:
    // the water reads its depth copy at gl_FragCoord times them.
    CHECK(passes.scene_pixels(640) == 429u);
    CHECK(passes.scene_pixels(360) == 241u);
    CHECK(fx->smaa == 0);
    CHECK(fx->reset_history == 1);
    const auto jitter = fx->jitter[0];
    fx = build();
    CHECK(fx->reset_history == 0);
    CHECK(fx->jitter[0] != jitter);
    camera.position.x += 300.0f;
    CHECK(build()->reset_history == 1);
    options.upscaler = render::Upscaler::Fsr1;
    CHECK(build()->temporal == 0);
    options.upscaler = render::Upscaler::Fsr3;
    CHECK(build()->reset_history == 1);
}

TEST_CASE("Portable effects: the fires' flames join the reflection of a zone the module draws") {
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    zone.terrain.push_back(panel(0.25f));
    zone.terrain.push_back(panel(0.50f));
    // Named, so the build makes draws of them (absent from the zone: slot 0 drawn).
    zone.terrain.front().materials.front().frames = {"floor.bmp"};
    zone.terrain.back().materials.front().frames = {"water.dds"};
    zone.terrain.back().materials.front().eqg_shader = assets::EqgShader::Water;
    render::FlyCamera camera;
    camera.position = {0.0f, 0.0f, 1.0f};
    const glm::mat4 vp(1.0f);
    render::SceneOptions options;
    options.shadow_size = 0;
    options.quality.reflections = true;
    render::SceneLighting light;
    light.light = glm::vec4(1.0f);
    // The reflection's flames: each a copy of the fire's draw (PortableFx, surface 11) from the mirrored view.
    const auto mirrored_flames = [&](render::PortableZone& scene) {
        std::vector<Draw> draws;
        scene.append(draws, vp, camera.position, 0, render::ScenePass::Lit);
        const auto first = draws.size();
        auto& fire = draws.emplace_back(upload(renderer));
        fire.blend = Blend::Additive;
        fire.light[15] = 11;
        render::PortableEffects passes;
        const auto* fx = passes.compose(draws, scene, first, camera, vp * glm::inverse(camera.view()), 640, 360, 0,
                                        options, light, {}, {}, 0);
        REQUIRE(fx);
        REQUIRE(passes.mirror_view());
        const auto& mirror = passes.mirror_view()->view_proj;
        int flames = 0;
        for (std::uint32_t i = fx->shadow_count; i < fx->shadow_count + fx->reflection_count; ++i) {
            if (draws[i].light[15] != 27.0f) continue;
            ++flames;
            CHECK(draws[i].blend == Blend::Additive);
            CHECK(glm::make_mat4(draws[i].transform) == mirror);
        }
        return flames;
    };
    const render::ZoneRenderOptions zone_options;
    render::PortableZone module_zone(renderer, zone, &zone_options);
    REQUIRE(module_zone.draws_itself());
    CHECK(module_zone.has_water() == std::optional<bool>(true)); // /debug_perfdump's zone line
    CHECK(mirrored_flames(module_zone) == 1);
    // A zone given as draws: its water reads the mirror at full light, through the shared surface shader, which has no
    // mirrored flame; none is added.
    render::PortableZone drawn_zone(renderer, zone);
    REQUIRE_FALSE(drawn_zone.draws_itself());
    CHECK_FALSE(drawn_zone.has_water().has_value()); // the draws' path cannot tell
    CHECK(mirrored_flames(drawn_zone) == 0);
}

TEST_CASE("Portable effects: a sun cascade is as large as Vulkan's, up to half the module's largest atlas") {
    render::PortableEffects passes;
    // A module that does not say takes 4096, as every module did: 2048 a cascade.
    CHECK(passes.atlas_tile(4096) == 2048u);
    CHECK(passes.atlas_tile(2048) == 2048u);
    CHECK(passes.atlas_tile(0) == 0u);
    CHECK(passes.atlas_tile(100) == 256u); // Vulkan's least (VkContext::sun_shadow_map_size)
    passes.set_atlas_max(8192);           // Direct3D 12's
    CHECK(passes.atlas_tile(4096) == 4096u); // High, as Vulkan's
    CHECK(passes.atlas_tile(8192) == 4096u); // the settings file's most: half the module's atlas
    passes.set_warm(render::rhi::kWarmSunAtlas, 4096);
    // The host's check takes the module's own largest.
    Recorder recorder;
    auto renderer = recorder.open();
    CHECK(renderer.shadow_atlas_max() == 4096u);
    std::array draws{upload(renderer)};
    Effects fx{};
    fx.shadow_size = 8192;
    CHECK_THROWS_AS(renderer.present(64, 64, draws, clear, {}, &fx), std::invalid_argument);
    fx.shadow_size = 4096;
    REQUIRE(renderer.present(64, 64, draws, clear, {}, &fx));
    Recorder larger;
    larger.atlas_max = 8192;
    auto module = larger.open();
    CHECK(module.shadow_atlas_max() == 8192u);
    std::array more{upload(module)};
    fx.shadow_size = 8192;
    REQUIRE(module.present(64, 64, more, clear, {}, &fx));
    fx.shadow_size = 16384;
    CHECK_THROWS_AS(module.present(64, 64, more, clear, {}, &fx), std::invalid_argument);
}

TEST_CASE("Portable effects: the flora's shadow cascades land in the atlas quarters the module's lookup reads") {
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    render::PortableZone scene(renderer, zone);
    render::FlyCamera camera;
    camera.position = {3, 4, 5};
    render::SceneOptions options;
    options.shadow_size = 2048;
    render::SceneLighting light;
    light.light = glm::vec4(1.0f);
    light.to_light = glm::vec4(glm::normalize(glm::vec3(0.3f, 0.2f, 1.0f)), 0.0f);
    const auto projection = render::scene_projection(camera, 640, 360, 1200);
    std::vector<Draw> draws(1);
    draws[0].light[15] = 4; // an actor: a caster in every cascade
    draws[0].vertices.id = 1;
    render::PortableEffects passes;
    const auto* fx = passes.compose(draws, scene, 0, camera, projection, 640, 360, 0, options, light, {}, {}, 0);
    REQUIRE(fx->shadow_count > 0);
    render::SceneLighting flora;
    passes.atlas_shadows(flora);
    CHECK(flora.shadow_params.x == 1.0f);
    CHECK(flora.shadow_params.y == doctest::Approx(1.0f / 4096.0f));
    CHECK(glm::vec3(flora.shadow_origin) == camera.position);
    CHECK(flora.shadow_splits == glm::make_vec4(fx->data[10]));
    for (int c = 0; c < 4; ++c) {
        // rhi_shared.glsl's shadowAt: the cascade's rows, then its quarter of the atlas.
        const glm::vec4 p(camera.position + camera.forward() * (5.0f + 40.0f * static_cast<float>(c)), 1.0f);
        const int row = 52 + c * 3;
        const glm::vec3 ndc(glm::dot(glm::make_vec4(fx->data[row]), p), glm::dot(glm::make_vec4(fx->data[row + 1]), p),
                            glm::dot(glm::make_vec4(fx->data[row + 2]), p));
        const glm::vec2 origin(static_cast<float>(c & 1) * 0.5f, static_cast<float>(c >> 1) * 0.5f);
        const glm::vec2 atlas = origin + glm::vec2(ndc) * glm::vec2(0.25f, -0.25f) + 0.25f;
        // flora.frag's and lawn.frag's blade_shadow: q.xy * 0.5 + 0.5 and q.z.
        const glm::vec4 s = flora.shadow_view_proj[static_cast<std::size_t>(c)] * p;
        const glm::vec3 q = glm::vec3(s) / s.w;
        CHECK(q.x * 0.5f + 0.5f == doctest::Approx(atlas.x).epsilon(1e-4));
        CHECK(q.y * 0.5f + 0.5f == doctest::Approx(atlas.y).epsilon(1e-4));
        CHECK(q.z == doctest::Approx(ndc.z).epsilon(1e-4));
    }
    // No shadow drawn: none for the flora either.
    options.shadow_size = 0;
    draws.assign(1, draws.back());
    passes.compose(draws, scene, 0, camera, projection, 640, 360, 0, options, light, {}, {}, 0);
    passes.atlas_shadows(flora);
    CHECK(flora.shadow_params.x == 0.0f);
}

TEST_CASE("Portable renderer zone: empty zones and invalid parts emit no draws or empty buffers") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    SUBCASE("No terrain or placements") {}
    SUBCASE("Broken index ranges, missing materials and incomplete triangles") {
        auto mesh = panel(0.5f);
        mesh.indices[2] = 99;
        mesh.parts.push_back({UINT32_MAX, 3, 0});
        mesh.parts.push_back({0, 2, 0});
        mesh.parts.push_back({0, 3, 2});
        zone.terrain.push_back(std::move(mesh));
    }
    SUBCASE("Repeated indices and non-finite transformed positions") {
        auto mesh = panel(0.5f);
        mesh.indices = {0, 0, 1, 1, 2, 2, 2, 1, 2};
        mesh.parts.front().index_count = 9;
        zone.terrain.push_back(std::move(mesh));
        zone.terrain.push_back(panel(std::numeric_limits<float>::infinity()));
        zone.terrain.push_back(panel(0.5f));
        zone.terrain.back().vertices[2].position.x = std::numeric_limits<float>::quiet_NaN();
    }
    SUBCASE("Invisible, empty overlay, distant LOD and missing model") {
        zone.terrain.push_back(panel(0.5f, assets::BlendMode::Invisible));
        zone.terrain.push_back(panel(0.5f));
        zone.terrain.back().parts[0].lod_near = 40;
        zone.terrain.push_back(panel(0.5f));
        zone.terrain.back().materials[0].effect.empty_overlay = true;
        zone.placements.emplace_back().actor = "NOT_PRESENT";
    }
    render::PortableZone scene(renderer, zone);
    std::vector<Draw> draws;
    scene.append(draws, glm::mat4(1), glm::vec3(0), 0);
    CHECK(draws.empty());
    CHECK(r.vertices.empty());
    CHECK(r.indices.empty());
}

TEST_CASE("Portable renderer zone: adjacent triangles share vertices within one material") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    auto mesh = panel(0.5f);
    mesh.vertices.push_back({{0.5f, 0.25f, 0.5f}});
    mesh.indices = {0, 1, 2, 2, 1, 3};
    mesh.parts.front().index_count = 6;
    zone.terrain.push_back(std::move(mesh));
    render::PortableZone scene(renderer, zone);
    CHECK(r.vertices.size() == 4);
    CHECK((r.indices == std::vector<std::uint32_t>{0, 1, 2, 2, 1, 3}));
}

TEST_CASE("Portable renderer zone: an index upload failure releases earlier uploads") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    zone.terrain.push_back(panel(0.5f));
    r.fail_upload = 3;
    CHECK_THROWS_AS(render::PortableZone(renderer, zone), std::runtime_error);
    REQUIRE(r.freed_buffers.size() == 1);
    CHECK(r.freed_buffers[0] == r.vb.id);
    REQUIRE(r.freed_textures.size() == 1);
    CHECK(r.freed_textures[0] == r.image.id);
    renderer.restart(true);
    CHECK(r.uploads == 3);
}

TEST_CASE("Portable renderer zone: placements transform geometry, preserve tints and cull in world space") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    zone.objects["ARCH"] = panel(0.125f);
    zone.draw_objects["ARCH"] = panel(0.25f);
    zone.draw_objects["ARCH"].vertices[0].normal = {0, 1, 2};
    zone.draw_objects["ARCH"].vertices[1].normal = {};
    auto& placement = zone.placements.emplace_back();
    placement.actor = "ARCH";
    placement.transform[2][2] = 2.0f;
    placement.transform[3] = {0.5f, -0.25f, 0.125f, 1};
    placement.vertex_colors = {0x80654321u};
    {
        render::PortableZone scene(renderer, zone);
        REQUIRE(r.vertices.size() == 3);
        CHECK((r.indices == std::vector<std::uint32_t>{0, 1, 2}));
        const auto& v = r.vertices[0];
        CHECK(v.x == 0.25f);
        CHECK(v.y == -0.5f);
        CHECK(v.z == 0.625f);
        CHECK(v.u == 0.125f);
        CHECK(v.v == 0.75f);
        CHECK(v.r == 0x21);
        CHECK(v.g == 0x43);
        CHECK(v.b == 0x65);
        CHECK(v.a == 255);
        CHECK(v.sky == doctest::Approx(128.0f / 255));
        CHECK(v.nx == 0);
        CHECK(v.ny == doctest::Approx(0.70710678f));
        CHECK(v.nz == doctest::Approx(0.70710678f));
        CHECK(r.vertices[1].r == 0x11);
        CHECK(r.vertices[1].nz == 1);
        game::SceneLight light;
        light.ambient.x = 0.25f;
        light.special_ambient.y = 0.5f;
        light.bounce.z = 0.625f;
        light.directional.x = 0.75f;
        light.direction = {0, 0.6f, -0.8f};
        scene.set_scene_light(light);
        std::vector<Draw> draws(1);
        glm::mat4 vp(1);
        vp[3][0] = 2.0f;
        scene.append(draws, vp, glm::vec3(0), 0);
        CHECK(draws.size() == 1);
        vp[3][0] = -0.5f;
        scene.append(draws, vp, glm::vec3(0), 0);
        REQUIRE(draws.size() == 2);
        CHECK(draws[1].transform[12] == -0.5f);
        CHECK(draws[1].index_count == 3);
        CHECK(draws[1].light[0] == 0.25f);
        CHECK(draws[1].light[3] == 0);
        CHECK(draws[1].light[5] == 0.5f);
        CHECK(draws[1].light[7] == 0.6f);
        CHECK(draws[1].light[10] == 0.625f);
        CHECK(draws[1].light[11] == -0.8f);
        CHECK(draws[1].light[12] == 0.75f);
        CHECK(renderer.present(8, 8, std::span(&draws[1], 1), clear));
    }
    CHECK(r.freed_buffers.size() == 2);
    CHECK(r.freed_textures.size() == 1);
}

TEST_CASE("Portable renderer zone: visible opaque and cutout draws precede back-to-front translucent materials") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    zone.terrain.push_back(panel(0.4f, assets::BlendMode::Invisible));
    zone.draw_terrain = {panel(0.25f, assets::BlendMode::Transparent50), panel(0.75f, assets::BlendMode::Additive),
                         panel(0.5f, assets::BlendMode::Masked), panel(0.125f), panel(-1.0f), panel(2.0f)};
    render::PortableZone scene(renderer, zone);
    std::vector<Draw> draws;
    scene.append(draws, glm::mat4(1), glm::vec3(0), 0);
    REQUIRE(draws.size() == 4);
    CHECK(draws[0].blend == Blend::Opaque);
    CHECK(draws[1].blend == Blend::Cutout);
    CHECK(draws[2].blend == Blend::Additive);
    CHECK(draws[3].blend == Blend::Alpha);
    REQUIRE(draws[3].first_index < r.indices.size());
    const auto vertex = r.indices[draws[3].first_index];
    REQUIRE(vertex < r.vertices.size());
    CHECK(r.vertices[vertex].a == 128);
    draws.clear();
    scene.append(draws, glm::mat4(1), glm::vec3(0, 0, 1), 0);
    REQUIRE(draws.size() == 4);
    CHECK(draws[2].blend == Blend::Alpha);
    CHECK(draws[3].blend == Blend::Additive);
}

TEST_CASE("Portable renderer zone: merge contiguous visible faces without drawing hidden ones") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    zone.terrain = {panel(0.1f), panel(0.2f, assets::BlendMode::Masked), panel(0.3f),
                    panel(-2.0f), panel(0.4f)};
    render::PortableZone scene(renderer, zone);
    std::vector<Draw> draws;
    scene.append(draws, glm::mat4(1), glm::vec3(0), 0);
    REQUIRE(draws.size() == 3);
    CHECK(draws[0].index_count == 6);
    CHECK(draws[1].index_count == 3);
    CHECK(draws[1].first_index == 9);
    CHECK(draws[2].blend == Blend::Cutout);
    CHECK(r.vertices[r.indices[3]].z == 0.3f);
    CHECK(r.vertices[r.indices[9]].z == 0.4f);
    CHECK(renderer.present(8, 8, draws, clear));
}

TEST_CASE("Portable renderer zone: texture animation advances at its authored interval and loops") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    auto mesh = panel(0.5f);
    auto& material = mesh.materials[0];
    material.frame_delay_ms = 100;
    material.frames = {"rhi_first.png", "rhi_second.png"};
    for (const auto& name : material.frames) {
        auto colour = pixel;
        if (name == material.frames.back()) colour[1] = std::byte{72};
        const auto png = encode_png_rgba(colour, 1, 1);
        const auto bytes = std::as_bytes(std::span(png));
        zone.generated_files[name].assign(bytes.begin(), bytes.end());
    }
    zone.terrain.push_back(std::move(mesh));
    render::PortableZone scene(renderer, zone);
    std::vector<Draw> draws;
    for (auto t : {0u, 99u, 100u, 200u}) scene.append(draws, glm::mat4(1), glm::vec3(0), t);
    REQUIRE(draws.size() == 4);
    CHECK(draws[0].texture.id == draws[1].texture.id);
    CHECK(draws[1].texture.id != draws[2].texture.id);
    CHECK(draws[3].texture.id == draws[0].texture.id);
    CHECK(renderer.has_texture(draws[2].texture));
}

TEST_CASE("Portable renderer zone: scene projection maps near to zero and far to one") {
    render::FlyCamera camera;
    camera.near_plane = 1.0f;
    const auto vp = render::scene_projection(camera, 640, 480, 256.0f) * camera.view();
    const auto depth = [&](float distance) {
        const auto point = vp * glm::vec4(distance, 0, 0, 1);
        return point.z / point.w;
    };
    CHECK(depth(1) == doctest::Approx(0.0f).epsilon(0.00001));
    CHECK(depth(256) == doctest::Approx(1.0f));
    CHECK(depth(2) < depth(4));
}

TEST_CASE("Portable renderer: deferred upload loss keeps a whole zone across failed replay") {
    Recorder r;
    auto renderer = r.open();
    renderer.defer_recovery();
    r.lose_uploads = 2;
    const auto draw = upload(renderer);
    CHECK_FALSE(renderer.device_lost_reason().empty());
    CHECK(r.creates == 1);
    CHECK(r.uploads == 1);
    const auto temp = renderer.texture(1, 1, pixel);
    renderer.release(temp);
    CHECK(r.freed_textures.empty());
    CHECK_THROWS_AS(renderer.present(8, 8, std::span(&draw, 1), clear), render::DeviceLost);
    CHECK(r.submits == 0);
    CHECK_THROWS_AS(renderer.restart(false), render::DeviceLost);
    CHECK_FALSE(renderer.device_lost_reason().empty());
    CHECK_THROWS_AS(renderer.present(8, 8, {}, clear), render::DeviceLost);
    const auto before = r.uploads;
    renderer.restart(false);
    CHECK(renderer.device_lost_reason().empty());
    CHECK(r.uploads == before + 3);
    REQUIRE(renderer.present(8, 8, std::span(&draw, 1), clear));
    REQUIRE(r.commands.size() == 1);
    CHECK(r.commands.front().vertices.id == r.vb.id);
    CHECK(r.commands.front().texture.id == r.image.id);
}

TEST_CASE("Portable renderer: a client recovers between frames and preserves scene samples and names") {
    Recorder r;
    auto renderer = r.open();
    renderer.defer_recovery();
    const auto draw = upload(renderer);
    const auto before = r.vb;
    renderer.set_msaa(4);
    r.results = {Status::DeviceLost, Status::Ok};
    const auto draw_frame = [&] { return renderer.present(8, 8, std::span(&draw, 1), clear); };
    CHECK_THROWS_AS(draw_frame(), render::DeviceLost);
    CHECK(r.creates == 1);
    CHECK(r.submits == 1);
    renderer.restart(false);
    CHECK(draw_frame());
    CHECK(r.creates == 2);
    CHECK(r.msaa == 4);
    REQUIRE(r.commands.size() == 1);
    CHECK(r.commands.front().vertices.id != before.id);
    CHECK(r.commands.front().vertices.id == r.vb.id);
    renderer.set_msaa(1);
    CHECK(draw_frame());
    CHECK(r.msaa == 1);
}

TEST_CASE("Portable renderer: the target rings reach the module with their places in the draw list checked") {
    Recorder recorder;
    auto renderer = recorder.open();
    std::array draws{upload(renderer), upload(renderer)};
    Rings rings{};
    rings.count = 1;
    rings.world_end = 1;
    rings.draw_at = 2; // after the last draw
    rings.rings[0].feet[3] = 3.0f;
    const auto submit = [&] { return renderer.present(64, 64, draws, clear, {}, nullptr, &rings); };
    REQUIRE(submit());
    REQUIRE(recorder.rings);
    CHECK(recorder.rings->count == 1);
    CHECK(recorder.rings->world_end == 1);
    CHECK(recorder.rings->draw_at == 2);
    CHECK(recorder.rings->rings[0].feet[3] == 3.0f);
    // None to draw: the module is given none.
    rings.count = 0;
    REQUIRE(submit());
    CHECK_FALSE(recorder.rings);
    REQUIRE(renderer.present(64, 64, draws, clear));
    CHECK_FALSE(recorder.rings);
    rings.count = 1;
    rings.world_end = 3; // past the list
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    rings.world_end = 2;
    rings.draw_at = 1; // drawn before the depth they lie on is copied
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    rings.draw_at = 2;
    rings.count = Rings::kMax + 1;
    CHECK_THROWS_AS(submit(), std::invalid_argument);
}

TEST_CASE("Target rings: either renderer's instance, and the module's block with its view and places") {
    render::TargetRing ring;
    ring.feet = {1, 2, 3};
    ring.radius = 5.0f;
    ring.color = {0.25f, 0.5f, 0.75f, 0.9f};
    ring.width = 0.2f;
    ring.spin = 1.5f;
    ring.facing = -0.5f;
    ring.pulse = 0.3f;
    ring.flash = 0.4f;
    ring.xray = 0.2f;
    ring.glow = 0.6f;
    const Ring packed = render::ring_instance(ring);
    CHECK(glm::make_vec4(packed.feet) == glm::vec4(1, 2, 3, 5));
    CHECK(glm::make_vec4(packed.color) == ring.color);
    CHECK(glm::make_vec4(packed.shape) == glm::vec4(0.2f, 1.5f, -0.5f, 1.0f + 0.6f * 5.0f)); // the height range
    CHECK(glm::make_vec4(packed.cues) == glm::vec4(0.3f, 0.4f, 0.2f, 0.6f));

    render::TargetRingBatch batch;
    batch.add(ring);
    batch.add(ring);
    render::TargetRingView view;
    view.view_proj[3][0] = 7.0f;
    view.camera = {10, 20, 30};
    view.forward = {0, 1, 0};
    view.near_plane = 0.5f;
    view.far_plane = 900.0f;
    view.haze = {0.1f, 0.2f, 1.0f, 0.4f};
    Rings out{};
    out.count = 7; // replaced
    render::fill_rings(view, batch, 4, 9, out);
    CHECK(out.count == 2);
    CHECK(out.view_proj[12] == 7.0f); // column-major, as a draw's transform
    CHECK(glm::make_vec3(out.camera) == view.camera);
    CHECK(glm::make_vec3(out.forward) == view.forward);
    CHECK(glm::make_vec4(out.haze) == view.haze);
    CHECK(out.near_plane == 0.5f);
    CHECK(out.far_plane == 900.0f);
    CHECK(out.world_end == 4);
    CHECK(out.draw_at == 9);
    CHECK(std::memcmp(&out.rings[1], &packed, sizeof(Ring)) == 0);
    // The rings never go before the depth they lie on is copied.
    render::fill_rings(view, batch, 6, 2, out);
    CHECK(out.draw_at == 6);
}

TEST_CASE("Portable effects: compose's map follows each draw to its new place, the blended after every solid one") {
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    render::PortableZone scene(renderer, zone);
    render::FlyCamera camera;
    render::PortableEffects passes;
    render::SceneOptions options;
    options.shadow_size = 0;
    const auto projection = render::scene_projection(camera, 640, 360, 1000.0f);
    std::vector<Draw> draws;
    const Blend blends[]{Blend::Alpha, Blend::Opaque, Blend::Additive, Blend::Cutout, Blend::Opaque};
    for (std::uint32_t i = 0; i < std::size(blends); ++i) {
        auto& d = draws.emplace_back(upload(renderer));
        d.blend = blends[i];
        d.first_index = i; // which draw it was
    }
    const auto before = draws;
    REQUIRE(passes.compose(draws, scene, 0, camera, projection, 640, 360, 0, options, {}, {}, {}, 0.0f));
    REQUIRE(draws.size() == before.size()); // no shadow or reflection passes here
    for (std::size_t i = 0; i < before.size(); ++i)
        CHECK(draws[passes.composed_index(i)].first_index == before[i].first_index);
    CHECK(passes.blended_begin() == 3);
    for (std::uint32_t i = 0; i < draws.size(); ++i)
        CHECK((draws[i].blend == Blend::Opaque || draws[i].blend == Blend::Cutout) == (i < passes.blended_begin()));
    CHECK(passes.composed_index(before.size()) == draws.size()); // past the last
    // What goes before a draw goes after the solid draws before it: the characters' opaque parts.
    CHECK(passes.composed_before(0) == 0);
    CHECK(passes.composed_before(2) == 1);
    CHECK(passes.composed_before(4) == 2);
    CHECK(passes.composed_before(before.size()) == 3);
}

TEST_CASE("Portable effects: the characters' cascades are the zone casters' matrices and scissors") {
    Recorder recorder;
    auto renderer = recorder.open();
    assets::Zone zone;
    render::PortableZone scene(renderer, zone);
    render::FlyCamera camera;
    camera.position = {3, 4, 5};
    render::SceneOptions options;
    options.shadow_size = 2048;
    render::SceneLighting light;
    light.light = glm::vec4(1.0f);
    light.to_light = glm::vec4(glm::normalize(glm::vec3(0.3f, 0.2f, 1.0f)), 0.0f);
    const auto projection = render::scene_projection(camera, 640, 360, 1200);
    std::vector<Draw> draws(1);
    draws[0].light[15] = 4; // a posed instance: a caster in every cascade
    draws[0].vertices.id = 1;
    render::PortableEffects passes;
    const auto* fx = passes.compose(draws, scene, 0, camera, projection, 640, 360, 0, options, light, {}, {}, 0);
    REQUIRE(fx->shadow_count > 0);
    const auto views = passes.shadow_views();
    REQUIRE(views.size() == 4);
    for (const auto& d : std::span(draws).first(fx->shadow_count)) {
        // The zone's caster in its cascade: the same scissor and matrix as one of the characters' cascades.
        const bool matched = std::any_of(views.begin(), views.end(), [&](const auto& v) {
            return v.x == d.x && v.y == d.y && v.width == d.width && v.height == d.height &&
                   std::equal(d.transform, d.transform + 16, glm::value_ptr(v.view_proj));
        });
        CHECK(matched);
    }
    CHECK_FALSE(passes.mirror_view()); // no water
    // No zone caster but the characters': the atlas is still drawn for them when asked.
    draws.clear();
    fx = passes.compose(draws, scene, 0, camera, projection, 640, 360, 0, options, light, {}, {}, 0);
    CHECK(fx->shadow_size == 0);
    CHECK(passes.shadow_views().empty());
    fx = passes.compose(draws, scene, 0, camera, projection, 640, 360, 0, options, light, {}, {}, 0, {}, true);
    CHECK(fx->shadow_count == 0);
    CHECK(fx->shadow_size == 4096);
    CHECK(passes.shadow_views().size() == 4);

    // A CPU-skinned actor that fades for the camera still casts from the unfaded vertices in every cascade.
    draws.assign(1, Draw{});
    draws.front().blend = Blend::Alpha;
    draws.front().light[15] = 4;
    Draw caster = draws.front();
    caster.blend = Blend::Cutout;
    caster.vertex_offset = 12;
    fx = passes.compose(draws, scene, 0, camera, projection, 640, 360, 0, options, light, {}, {}, 0, {}, true,
                        std::span(&caster, 1));
    REQUIRE(fx->shadow_count == 4);
    REQUIRE(draws.size() == 5);
    for (const auto& d : std::span(draws).first(fx->shadow_count)) {
        CHECK(d.blend == Blend::Cutout);
        CHECK(d.vertex_offset == 12);
    }
    CHECK(draws.back().blend == Blend::Alpha);
    CHECK(draws.back().vertex_offset == 0);
}

TEST_CASE("Portable renderer: the flora reaches the module with its pictures as the device names them") {
    Recorder recorder;
    auto renderer = recorder.open();
    std::array draws{upload(renderer)};
    const auto picture = renderer.texture(1, 1, pixel);
    const auto native = recorder.image.id;
    REQUIRE(native != picture.id);
    std::array<float, 8> lighting{};
    std::array<float, 40> frame{};
    std::array<std::byte, 2 * Flora::kPlantBytes> plants{};
    Flora flora{};
    flora.lighting = lighting.data();
    flora.lighting_bytes = sizeof(lighting);
    flora.frame = frame.data();
    flora.frame_bytes = sizeof(frame);
    flora.plants = plants.data();
    flora.plant_count = 2;
    flora.textures[0] = picture;
    flora.texture_count = 1;
    flora.draws[0] = {0, 12, 0, 2, {}};
    flora.draw_count = 1;
    flora.draw_at = 1; // after the last draw
    const auto submit = [&] { return renderer.present(64, 64, draws, clear, {}, nullptr, nullptr, &flora); };
    REQUIRE(submit());
    REQUIRE(recorder.flora);
    CHECK(recorder.flora->textures[0].id == native);
    CHECK(recorder.flora->plant_count == 2);
    CHECK(recorder.flora->draws[0].count == 2);
    // None to draw: the module is given none.
    flora.draw_count = 0;
    REQUIRE(submit());
    CHECK_FALSE(recorder.flora);
    flora.draw_count = 1;
    flora.draws[0].count = 3; // past the instances
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    flora.draws[0].count = 2;
    flora.draw_at = 2; // past the list
    CHECK_THROWS_AS(submit(), std::invalid_argument);
    flora.draw_at = 1;
    flora.textures[0].id = 999999; // not a texture the renderer holds
    CHECK_THROWS_AS(submit(), std::invalid_argument);
}

TEST_CASE("Portable renderer: the characters reach the module as the device names them, their parts checked") {
    Recorder recorder;
    auto renderer = recorder.open();
    std::array draws{upload(renderer)};
    // Three vertices (render::ActorVertex) and a triangle of them.
    std::array<std::byte, 3 * Actors::kVertexBytes> vertex_bytes{};
    const auto vertices = renderer.raw(vertex_bytes);
    const auto raw_native = recorder.raw_buffer.id;
    CHECK(recorder.raw.size() == vertex_bytes.size());
    const auto indices = renderer.indices(triangle);
    const auto index_native = recorder.ib.id;
    const auto image = renderer.texture(1, 1, pixel);
    const auto image_native = recorder.image.id;
    CHECK_THROWS_AS(renderer.raw(std::array<std::byte, 3>{}), std::invalid_argument); // not whole words

    std::array<float, 16> bones{};
    std::array<float, 4> lighting{};
    std::array<std::byte, Actors::kViewBytes> view{};
    std::array textures{image};
    ActorPart part{};
    part.vertices = vertices;
    part.indices = indices;
    part.index_count = 3;
    part.push[1] = 7; // the bone offset, passed as it is
    part.front_ccw = 1; // an EQG model's winding, passed as it is
    Actors actors{};
    actors.bones = bones.data();
    actors.bone_bytes = sizeof(bones);
    actors.lighting = lighting.data();
    actors.lighting_bytes = sizeof(lighting);
    actors.views = view.data();
    actors.view_count = 1;
    actors.textures = textures.data();
    actors.texture_count = 1;
    actors.parts = &part;
    actors.part_count = 1;
    actors.opaque = {0, 1};
    actors.opaque_at = actors.translucent_at = 1; // after the last draw
    const auto submit = [&](const Effects* effects = nullptr) {
        return renderer.present(64, 64, draws, clear, {}, effects, nullptr, nullptr, &actors);
    };
    REQUIRE(submit());
    REQUIRE(recorder.actors);
    REQUIRE(recorder.actor_parts.size() == 1);
    CHECK(recorder.actor_parts[0].vertices.id == raw_native);
    CHECK(recorder.actor_parts[0].indices.id == index_native);
    CHECK(recorder.actor_parts[0].push[1] == 7);
    CHECK(recorder.actor_parts[0].front_ccw == 1);
    REQUIRE(recorder.actor_textures.size() == 1);
    CHECK(recorder.actor_textures[0].id == image_native);
    CHECK(recorder.actors->opaque.count == 1);

    const auto refused = [&](auto&& change, const Effects* effects = nullptr) {
        const auto kept = actors;
        const auto kept_part = part;
        change();
        CHECK_THROWS_AS(submit(effects), std::invalid_argument);
        actors = kept;
        part = kept_part;
    };
    refused([&] { part.view = 1; });                      // past the views
    refused([&] { part.pass = 3; });                      // no such pipeline
    refused([&] { part.two_sided = 2; });                 // culling is 0 or 1
    refused([&] { part.front_ccw = 2; });
    refused([&] { part.index_count = 6; });               // past its indices
    refused([&] { part.vertices = indices; });            // not a raw buffer
    refused([&] { part.indices = vertices; });            // not an index buffer
    refused([&] { actors.opaque = {0, 2}; });             // past the parts
    refused([&] { actors.opaque_at = 2; });               // past the draws
    refused([&] { actors.bone_bytes = 8; });              // not whole matrices
    refused([&] { textures[0].id = 999999; });            // not a texture the renderer holds
    textures[0] = image;
    refused([&] { actors.view_count = Actors::kMaxViews + 1; });
    refused([&] { actors.cascade_count = 1; actors.cascades[0].parts = {0, 1}; }); // no shadow atlas
    refused([&] { actors.mirror = {0, 1}; });             // no effects, no reflection
    refused([&] { actors.lamp_face_count = 1; actors.lamp_faces[0] = {{0, 1}, 0, 0}; }); // no lamp map
    refused([&] { actors.grid[0] = vertices; });          // a grid needs all three buffers and the frame's entries
    // A vertex buffer too short for the triangle's indices.
    const auto short_vertices = renderer.raw(std::array<std::byte, 2 * Actors::kVertexBytes>{});
    refused([&] { part.vertices = short_vertices; });
    // A grid with its entries and constants.
    std::array<std::int32_t, 1> shadows{-1};
    std::array<float, 4> constants{};
    actors.grid[0] = actors.grid[1] = actors.grid[2] = vertices;
    actors.lamp_shadows = shadows.data();
    actors.lamp_shadow_bytes = sizeof(shadows);
    actors.lamp_constants = constants.data();
    actors.lamp_constant_bytes = sizeof(constants);
    REQUIRE(submit());
    CHECK(recorder.actors->grid[2].id == raw_native);
    // None to draw: the module is given none.
    actors.part_count = 0;
    REQUIRE(submit());
    CHECK_FALSE(recorder.actors);
}

TEST_CASE("Portable renderer: a module without rhi::kDrawsActors is never given characters") {
    Recorder recorder;
    constexpr Backend api{kVersion, "test", "record", Recorder::create, Recorder::destroy};
    render::Renderer renderer(api, {.sdl_window = &recorder});
    CHECK_FALSE(renderer.draws_actors());
    std::array draws{upload(renderer)};
    std::array<std::byte, 3 * Actors::kVertexBytes> vertex_bytes{};
    std::array<float, 16> bones{};
    std::array<float, 4> lighting{};
    std::array<std::byte, Actors::kViewBytes> view{};
    std::array textures{renderer.texture(1, 1, pixel)};
    ActorPart part{};
    part.vertices = renderer.raw(vertex_bytes);
    part.indices = renderer.indices(triangle);
    part.index_count = 3;
    Actors actors{};
    actors.bones = bones.data();
    actors.bone_bytes = sizeof(bones);
    actors.lighting = lighting.data();
    actors.lighting_bytes = sizeof(lighting);
    actors.views = view.data();
    actors.view_count = 1;
    actors.textures = textures.data();
    actors.texture_count = 1;
    actors.parts = &part;
    actors.part_count = 1;
    actors.opaque = {0, 1};
    CHECK_THROWS_AS(renderer.present(64, 64, draws, clear, {}, nullptr, nullptr, nullptr, &actors),
                    std::invalid_argument);
    CHECK(renderer.present(64, 64, draws, clear));
}

// rhi::Zone's sizes are the host's own layouts (render/zone_build.h, render/zone_draw_plan.h).
static_assert(sizeof(render::ZoneGpuVertex) == Zone::kVertexBytes);
static_assert(sizeof(render::ZoneGpuInstance) == Zone::kInstanceBytes);
static_assert(sizeof(render::ZonePush) == sizeof(ZoneRun::push));

TEST_CASE("Portable renderer: the zone reaches the module as the device names it, its runs checked") {
    Recorder r;
    auto renderer = r.open();
    CHECK(renderer.draws_zone());
    std::array draws{upload(renderer), upload(renderer)};
    std::array<std::byte, 3 * Zone::kVertexBytes> vertex_bytes{};
    std::array<std::byte, 3 * Zone::kInstanceBytes> instance_bytes{};
    std::array<float, 32> scene{};
    std::array<float, 24> motions{};
    std::array textures{renderer.texture(1, 1, pixel), renderer.texture(1, 1, pixel)};
    Zone zone{};
    zone.vertices = renderer.raw(vertex_bytes);
    zone.instances = renderer.raw(instance_bytes);
    zone.indices = renderer.indices(triangle);
    zone.scene = scene.data();
    zone.scene_bytes = sizeof(scene);
    zone.motions = motions.data();
    zone.motion_bytes = sizeof(motions);
    zone.textures = textures.data();
    zone.texture_count = 2;
    std::array<ZoneRun, 3> runs{};
    for (auto& run : runs) run.index_count = 3;
    runs[1].pass = 1;
    runs[1].first_instance = 1;
    runs[1].instance_count = 2;
    runs[2].two_sided = 1;
    zone.runs = runs.data();
    zone.run_count = 3;
    zone.opaque = {0, 1};
    zone.translucent = {1, 2};
    zone.opaque_at = 1;
    zone.translucent_at = 2;
    zone.water_copies = 1;
    const auto present = [&](const Zone& z, const Effects* effects = nullptr) {
        return renderer.present(64, 64, draws, clear, {}, effects, nullptr, nullptr, nullptr, &z);
    };
    REQUIRE(present(zone));
    REQUIRE(r.zone);
    CHECK(r.zone->vertices.id == r.raw_buffer.id - 1); // the device's own names
    CHECK(r.zone->indices.id == r.ib.id);
    CHECK(r.zone->scene == scene.data());
    REQUIRE(r.zone_runs.size() == 3);
    CHECK(r.zone_runs[1].instance_count == 2);
    REQUIRE(r.zone_textures.size() == 2);
    CHECK(r.zone_textures[0].id != textures[0].id);
    CHECK(r.zone_textures[1].id == r.image.id);

    const auto refused = [&](auto change, const Effects* effects = nullptr) {
        Zone z = zone;
        auto copy = runs;
        z.runs = copy.data();
        change(z, copy);
        CHECK_THROWS_AS(present(z, effects), std::invalid_argument);
    };
    using Runs = std::array<ZoneRun, 3>;
    refused([](Zone& z, Runs&) { z.vertices = z.indices; });              // not raw
    refused([](Zone& z, Runs&) { z.scene_bytes = 20; });                  // not std140 whole
    refused([](Zone& z, Runs&) { z.motion_bytes = 0; });
    refused([](Zone& z, Runs&) { z.translucent = {2, 2}; });              // past the runs
    refused([](Zone& z, Runs&) { z.opaque_at = 3; });                     // past the draws
    refused([](Zone& z, Runs&) { z.texture_count = 0; });
    refused([](Zone&, Runs& c) { c[0].index_count = 6; });                // past the indices
    refused([](Zone&, Runs& c) { c[1].instance_count = 3; });             // past the instances
    refused([](Zone&, Runs& c) { c[2].pass = 3; });
    refused([](Zone&, Runs& c) { c[0].ground_overlay = 2; });
    refused([](Zone& z, Runs&) { z.mirror = {0, 1}; });                   // no effects, no reflection
    refused([](Zone& z, Runs&) { z.mirror_slot = 2; });                   // past the textures
    refused([](Zone& z, Runs&) { z.cascade_count = 1; });                 // no shadow atlas
    Effects effects{};
    effects.shadow_size = 256;
    refused([](Zone& z, Runs&) {
        z.cascade_count = 1;
        z.cascades[0] = {{0, 1}, 0, 0, 128, 128}; // no casters' block
    }, &effects);
    refused([&](Zone& z, Runs&) {
        z.cascade_count = 1;
        z.cascades[0] = {{0, 1}, 128, 0, 256, 128}; // past the atlas
        z.caster_scene = scene.data();
        z.caster_scene_bytes = sizeof(scene);
    }, &effects);
    {
        // The cascades and the reflection, with the effects they draw into.
        Zone lit = zone;
        lit.cascade_count = 1;
        lit.cascades[0] = {{0, 1}, 0, 0, 128, 128};
        lit.caster_scene = scene.data();
        lit.caster_scene_bytes = sizeof(scene);
        lit.mirror = {0, 1};
        lit.mirror_slot = 1;
        std::array<Draw, 2> lit_draws{upload(renderer), upload(renderer)};
        CHECK(renderer.present(64, 64, lit_draws, clear, {}, &effects, nullptr, nullptr, nullptr, &lit));
        REQUIRE(r.zone);
        CHECK(r.zone->mirror_slot == 1);
        CHECK(r.zone->caster_scene == scene.data());
    }
    refused([&](Zone& z, Runs&) { z.grid[1] = z.vertices; });           // no lights, yet cells
    // Vertices the indices reach past: a run's own indices are read.
    std::array<std::uint32_t, 3> far{0, 1, 5};
    refused([&](Zone& z, Runs&) { z.indices = renderer.indices(far); });

    CHECK(present(zone));
    Zone none = zone;
    none.run_count = 0;
    REQUIRE(present(none));
    CHECK_FALSE(r.zone); // no runs: no zone
}

TEST_CASE("Portable renderer: a module without rhi::kDrawsZone is never given the zone") {
    Recorder recorder;
    constexpr Backend api{kVersion, "test", "record", Recorder::create, Recorder::destroy, Surface::Native,
                          kDrawsActors};
    render::Renderer renderer(api, {.sdl_window = &recorder});
    CHECK_FALSE(renderer.draws_zone());
    std::array draws{upload(renderer)};
    std::array<std::byte, 3 * Zone::kVertexBytes> vertex_bytes{};
    std::array<std::byte, Zone::kInstanceBytes> instance_bytes{};
    std::array<float, 4> scene{};
    std::array textures{renderer.texture(1, 1, pixel)};
    ZoneRun run{};
    run.index_count = 3;
    Zone zone{};
    zone.vertices = renderer.raw(vertex_bytes);
    zone.instances = renderer.raw(instance_bytes);
    zone.indices = renderer.indices(triangle);
    zone.scene = scene.data();
    zone.scene_bytes = sizeof(scene);
    zone.textures = textures.data();
    zone.texture_count = 1;
    zone.runs = &run;
    zone.run_count = 1;
    zone.opaque = {0, 1};
    CHECK_THROWS_AS(renderer.present(64, 64, draws, clear, {}, nullptr, nullptr, nullptr, nullptr, &zone),
                    std::invalid_argument);
    CHECK(renderer.present(64, 64, draws, clear));
}

// rhi::Objects' sizes are the host's own layouts (render/object_build.h, render/object_plan.h).
static_assert(sizeof(render::ObjectVertex) == Objects::kVertexBytes);
static_assert(sizeof(glm::mat4) == Objects::kMatrixBytes);
static_assert(sizeof(render::ObjectPush) == sizeof(ObjectPart::push));
static_assert(offsetof(render::ObjectPush, texture) == Objects::kPushTexture * 4);
static_assert(offsetof(render::ObjectPush, instance) == Objects::kPushInstance * 4);
static_assert(offsetof(render::ObjectPush, maps) == Objects::kPushMaps * 4);

TEST_CASE("Portable renderer: the objects reach the module as the device names them, their parts checked") {
    Recorder r;
    auto renderer = r.open();
    CHECK(renderer.draws_objects());
    std::array draws{upload(renderer), upload(renderer)};
    std::array<std::byte, 3 * Objects::kVertexBytes> vertex_bytes{};
    std::array<glm::mat4, 2> matrices{glm::mat4(1.0f), glm::mat4(1.0f)};
    std::array<float, 8> lighting{};
    std::array textures{renderer.texture(1, 1, pixel), renderer.texture(1, 1, pixel)};
    const auto vertices = renderer.raw(vertex_bytes);
    const auto indices = renderer.indices(triangle);
    Objects objects{};
    objects.matrices = matrices.data();
    objects.matrix_bytes = sizeof(matrices);
    objects.lighting = lighting.data();
    objects.lighting_bytes = sizeof(lighting);
    objects.textures = textures.data();
    objects.texture_count = 2;
    std::array<ObjectPart, 3> parts{};
    for (auto& part : parts) {
        part.vertices = vertices;
        part.indices = indices;
        part.index_count = 3;
    }
    parts[1].pass = 1;
    parts[1].push[Objects::kPushInstance] = 1;
    parts[1].push[Objects::kPushTexture] = 1 | (1u << 16);
    parts[2].pass = 2;
    parts[2].two_sided = 1;
    parts[2].push[Objects::kPushMaps] = 1;
    objects.parts = parts.data();
    objects.part_count = 3;
    objects.opaque = {0, 1};
    objects.translucent = {1, 2};
    objects.opaque_at = 1;
    objects.translucent_at = 2;
    const auto present = [&](const Objects& o, const Effects* effects = nullptr) {
        return renderer.present(64, 64, draws, clear, {}, effects, nullptr, nullptr, nullptr, nullptr, &o);
    };
    REQUIRE(present(objects));
    REQUIRE(r.objects);
    CHECK(r.objects->matrices == matrices.data());
    REQUIRE(r.object_parts.size() == 3);
    CHECK(r.object_parts[0].vertices.id == r.raw_buffer.id); // the device's own names
    CHECK(r.object_parts[0].indices.id == r.ib.id);
    CHECK(r.object_parts[1].push[Objects::kPushInstance] == 1);
    REQUIRE(r.object_textures.size() == 2);
    CHECK(r.object_textures[0].id != textures[0].id);
    CHECK(r.object_textures[1].id == r.image.id);

    const auto refused = [&](auto change, const Effects* effects = nullptr) {
        Objects o = objects;
        auto copy = parts;
        o.parts = copy.data();
        change(o, copy);
        CHECK_THROWS_AS(present(o, effects), std::invalid_argument);
    };
    using Parts = std::array<ObjectPart, 3>;
    refused([](Objects&, Parts& c) { c[0].vertices = c[0].indices; });       // not raw
    refused([](Objects& o, Parts&) { o.matrix_bytes = 40; });                 // not whole matrices
    refused([](Objects& o, Parts&) { o.lighting_bytes = 20; });
    refused([](Objects& o, Parts&) { o.translucent = {2, 2}; });              // past the parts
    refused([](Objects& o, Parts&) { o.opaque_at = 3; });                     // past the draws
    refused([](Objects& o, Parts&) { o.texture_count = 0; });
    refused([](Objects&, Parts& c) { c[0].index_count = 6; });                // past the indices
    refused([](Objects&, Parts& c) { c[1].push[Objects::kPushInstance] = 2; }); // past the matrices
    refused([](Objects&, Parts& c) { c[1].push[Objects::kPushTexture] = 2; });  // past the textures
    refused([](Objects& o, Parts&) {
        o.lamp_face_count = 1;
        o.lamp_faces[0] = {{0, 1}, 0, 0}; // no lamp map
    });
    refused([](Objects&, Parts& c) { c[1].push[Objects::kPushTexture] = 2u << 16; }); // its normal map too
    refused([](Objects&, Parts& c) { c[2].push[Objects::kPushMaps] = 2u << 16; });
    refused([](Objects&, Parts& c) { c[2].pass = 3; });
    refused([](Objects&, Parts& c) { c[2].front_ccw = 2; });
    refused([](Objects& o, Parts&) { o.mirror = {0, 1}; });                   // no effects, no reflection
    refused([](Objects& o, Parts&) { o.cascade_count = 1; });                 // no shadow atlas
    Effects effects{};
    effects.shadow_size = 256;
    refused([](Objects& o, Parts&) {
        o.cascade_count = 1;
        o.cascades[0] = {{0, 1}, 128, 0, 256, 128}; // past the atlas
    }, &effects);
    {
        // The cascades and the reflection, with the effects they draw into.
        Objects lit = objects;
        lit.cascade_count = 1;
        lit.cascades[0] = {{0, 1}, 0, 0, 128, 128};
        lit.mirror = {0, 1};
        CHECK(present(lit, &effects));
        REQUIRE(r.objects);
        CHECK(r.objects->cascade_count == 1);
        CHECK(r.objects->mirror.count == 1);
    }
    refused([&](Objects& o, Parts&) { o.grid[1] = vertices; });            // no lights, yet cells
    // Vertices the indices reach past: a part's own indices are read.
    std::array<std::uint32_t, 3> far{0, 1, 5};
    const auto far_indices = renderer.indices(far);
    refused([&](Objects&, Parts& c) { c[0].indices = far_indices; });

    CHECK(present(objects));
    Objects none = objects;
    none.part_count = 0;
    REQUIRE(present(none));
    CHECK_FALSE(r.objects); // no parts: no objects
}

TEST_CASE("Portable renderer: a module without rhi::kDrawsObjects is never given the objects") {
    Recorder recorder;
    constexpr Backend api{kVersion, "test", "record", Recorder::create, Recorder::destroy, Surface::Native,
                          kDrawsActors | kDrawsZone};
    render::Renderer renderer(api, {.sdl_window = &recorder});
    CHECK_FALSE(renderer.draws_objects());
    std::array draws{upload(renderer)};
    std::array<std::byte, 3 * Objects::kVertexBytes> vertex_bytes{};
    glm::mat4 matrix(1.0f);
    std::array<float, 4> lighting{};
    std::array textures{renderer.texture(1, 1, pixel)};
    ObjectPart part{};
    part.vertices = renderer.raw(vertex_bytes);
    part.indices = renderer.indices(triangle);
    part.index_count = 3;
    Objects objects{};
    objects.matrices = &matrix;
    objects.matrix_bytes = sizeof(matrix);
    objects.lighting = lighting.data();
    objects.lighting_bytes = sizeof(lighting);
    objects.textures = textures.data();
    objects.texture_count = 1;
    objects.parts = &part;
    objects.part_count = 1;
    objects.opaque = {0, 1};
    CHECK_THROWS_AS(
        renderer.present(64, 64, draws, clear, {}, nullptr, nullptr, nullptr, nullptr, nullptr, &objects),
        std::invalid_argument);
    CHECK(renderer.present(64, 64, draws, clear));
}

TEST_CASE("Portable renderer: the particles reach the module as the device names their textures, checked") {
    Recorder recorder;
    recorder.features |= kDrawsParticles;
    auto renderer = recorder.open();
    REQUIRE(renderer.draws_particles());
    std::array draws{upload(renderer)};
    const auto picture = renderer.texture(1, 1, pixel);
    const auto native = recorder.image.id;
    REQUIRE(native != picture.id);
    std::array<render::ParticleVertex, 12> vertices{};
    for (auto& v : vertices) v.texture = 1u | render::kParticleAdditiveBit; // slot 1, the bits besides
    std::array textures{draws[0].texture, picture};
    std::array runs{ParticleRun{0, 6, 0}, ParticleRun{6, 6, 2}};
    Particles particles{};
    particles.vertices = vertices.data();
    particles.vertex_count = 12;
    particles.runs = runs.data();
    particles.run_count = 2;
    particles.textures = textures.data();
    particles.texture_count = 2;
    particles.streams[0] = {0, 1, 1, {}};
    particles.streams[1] = {1, 1, 0, {}};
    particles.stream_count = 2;
    const auto submit = [&] {
        return renderer.present(64, 64, draws, clear, {}, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                &particles);
    };
    REQUIRE(submit());
    REQUIRE(recorder.particles);
    CHECK(recorder.particles->stream_count == 2);
    CHECK(recorder.particles->streams[1].draw_at == 0);
    REQUIRE(recorder.particle_textures.size() == 2);
    CHECK(recorder.particle_textures[1].id == native);
    // None to draw: the module is given none.
    particles.stream_count = 0;
    REQUIRE(submit());
    CHECK_FALSE(recorder.particles);
    particles.stream_count = 2;
    const auto refused = [&] { CHECK_THROWS_AS(submit(), std::invalid_argument); };
    runs[1].count = 9; // past the vertices
    refused();
    runs[1].count = 4; // not whole triangles
    refused();
    runs[1] = {6, 6, 3}; // no such pass
    refused();
    runs[1].pass = 1;
    particles.streams[1].run_count = 2; // past the runs
    refused();
    particles.streams[1].run_count = 1;
    particles.streams[0].draw_at = 2; // past the list
    refused();
    particles.streams[0].draw_at = 1;
    vertices[7].texture = 2u; // a slot past the textures
    refused();
    vertices[7].texture = 1u;
    textures[1].id = 999999; // not a texture the renderer holds
    refused();
    textures[1] = picture;
    REQUIRE(submit());

    // A module without the flag is never given them.
    Recorder plain;
    auto without = plain.open();
    CHECK_FALSE(without.draws_particles());
    std::array plain_draws{upload(without)};
    std::array plain_textures{plain_draws[0].texture, plain_draws[0].texture};
    particles.textures = plain_textures.data();
    CHECK_THROWS_AS(without.present(64, 64, plain_draws, clear, {}, nullptr, nullptr, nullptr, nullptr, nullptr,
                                    nullptr, &particles),
                    std::invalid_argument);
}

TEST_CASE("Portable renderer zone: a module that draws the zone gets the Vulkan renderer's build as runs") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    const auto textured = [](assets::Mesh mesh, const char* name) {
        mesh.materials[0].frames = {name}; // absent from the zone: slot 0 drawn
        return mesh;
    };
    zone.terrain.push_back(textured(panel(0.25f), "floor.bmp"));
    zone.terrain.push_back(textured(panel(0.4f, assets::BlendMode::Transparent50), "glass.bmp"));
    auto water = textured(panel(0.5f), "water.dds");
    water.materials[0].eqg_shader = assets::EqgShader::Water;
    zone.terrain.push_back(water);
    const render::ZoneRenderOptions options;
    render::PortableZone scene(renderer, zone, &options);
    REQUIRE(scene.draws_itself());
    std::vector<Draw> draws;
    scene.append(draws, glm::mat4(1), glm::vec3(0), 0);
    CHECK(draws.empty()); // the module draws it
    draws.push_back(upload(renderer));

    render::SceneLighting lighting{};
    render::PortableZoneScene frame;
    frame.lighting = &lighting;
    frame.eye = glm::vec3(0, 0, -1);
    frame.opaque_at = 0;
    frame.translucent_at = 1;
    SUBCASE("classic: the whole zone before the characters") {
        const auto* z = scene.finish(frame);
        REQUIRE(z);
        CHECK(z->opaque.count == 3);
        CHECK(z->translucent.count == 0);
        CHECK_FALSE(z->water_copies);
        REQUIRE(renderer.present(64, 64, draws, clear, {}, nullptr, nullptr, nullptr, nullptr, z));
        REQUIRE(r.zone);
        CHECK(r.zone_runs.size() == 3);
        CHECK(r.zone->texture_count >= 2); // white, then the reflection's slot
    }
    SUBCASE("modern: the water first after the opaque scene, reading its copies") {
        lighting.params.x = 1.0f;
        frame.modern = true;
        const auto* z = scene.finish(frame);
        REQUIRE(z);
        CHECK(z->opaque.count == 1);
        REQUIRE(z->translucent.count == 2);
        const auto& first = z->runs[z->translucent.first];
        CHECK((first.push[6] & render::zone_flags::kWaterSurface) != 0); // tex2.z: the water's flags
        CHECK((first.push[6] & render::zone_flags::kWaterCopies) != 0);
        CHECK(first.pass == 1); // drawn blended
        CHECK(first.ground_overlay == 0);
        CHECK(z->water_copies);
        CHECK(z->runs[z->translucent.first + 1].pass == 1);
        REQUIRE(renderer.present(64, 64, draws, clear, {}, nullptr, nullptr, nullptr, nullptr, z));
        CHECK(r.zone_runs.size() == 3);
        // Its height for the reflection is the water's (the build's own water draws).
        CHECK(scene.water_height(glm::mat4(1), glm::vec3(0, 0, 2)).value_or(0.0f) == doctest::Approx(0.5f));
    }
    SUBCASE("modern with the depth pre-pass: the floor's depth first, its colour tested equal after the characters") {
        lighting.params.x = 1.0f;
        frame.modern = true;
        frame.depth_prepass = true;
        const auto* z = scene.finish(frame);
        REQUIRE(z);
        REQUIRE(z->depth.count == 1); // the floor, solid; neither the glass nor the water
        CHECK(z->runs[z->depth.first].pass == kZonePassDepthSolid);
        REQUIRE(z->opaque.count == 1);
        CHECK(z->runs[z->opaque.first].pass == kZonePassEqual);
        CHECK(z->runs[z->opaque.first].index_count == z->runs[z->depth.first].index_count);
        CHECK(z->colour_after_opaque == 1);
        CHECK(z->translucent.count == 2); // as without it
        Effects fx{};
        REQUIRE(renderer.present(64, 64, draws, clear, {}, &fx, nullptr, nullptr, nullptr, z));
        CHECK(r.zone->depth.count == 1);
        // The host refuses a colour run among the depth runs, and a depth run among the scene's.
        auto bad = *z;
        auto runs = std::vector<ZoneRun>(z->runs, z->runs + z->run_count);
        bad.runs = runs.data();
        runs[z->depth.first].pass = 0;
        CHECK_THROWS_AS(renderer.present(64, 64, draws, clear, {}, &fx, nullptr, nullptr, nullptr, &bad),
                        std::invalid_argument);
        runs[z->depth.first].pass = kZonePassDepthSolid;
        runs[z->opaque.first].pass = kZonePassDepth;
        CHECK_THROWS_AS(renderer.present(64, 64, draws, clear, {}, &fx, nullptr, nullptr, nullptr, &bad),
                        std::invalid_argument);
        runs[z->opaque.first].pass = kZonePassEqual;
        // Without effects (the classic scene) there is no pre-pass.
        CHECK_THROWS_AS(renderer.present(64, 64, draws, clear, {}, nullptr, nullptr, nullptr, nullptr, &bad),
                        std::invalid_argument);
        REQUIRE(renderer.present(64, 64, draws, clear, {}, &fx, nullptr, nullptr, nullptr, &bad));
    }
    SUBCASE("classic with the pre-pass asked: none") {
        frame.depth_prepass = true;
        const auto* z = scene.finish(frame);
        REQUIRE(z);
        CHECK(z->depth.count == 0);
        CHECK(z->colour_after_opaque == 0);
        CHECK(z->runs[z->opaque.first].pass == 0);
    }
}

TEST_CASE("Portable renderer zone: a layer of the ground over its base is marked for the module") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    zone.terrain.push_back(panel(0.25f));
    zone.terrain.push_back(panel(0.25f, assets::BlendMode::Transparent50));
    zone.terrain.back().materials.front().eqg_shader = assets::EqgShader::WldDetail;
    for (auto& mesh : zone.terrain) mesh.materials.front().frames = {"ground.bmp"}; // absent: slot 0 drawn
    const render::ZoneRenderOptions options;
    render::PortableZone scene(renderer, zone, &options);

    render::SceneLighting lighting{};
    lighting.params.x = 1.0f;
    render::PortableZoneScene frame;
    frame.lighting = &lighting;
    frame.eye = glm::vec3(0, 0, -1);
    frame.modern = true;
    const auto* z = scene.finish(frame);
    REQUIRE(z);
    REQUIRE(z->opaque.count == 2); // the layer draws with its base, before the characters
    const auto& base = z->runs[z->opaque.first];
    const auto& layer = z->runs[z->opaque.first + 1];
    CHECK(base.pass == 0);
    CHECK(base.ground_overlay == 0);
    CHECK(layer.pass == 1);
    CHECK(layer.ground_overlay == 1);
}

TEST_CASE("Portable renderer zone: a lamp's cube is drawn over three frames, two faces each, as Vulkan's") {
    Recorder r;
    r.features |= kDrawsLampShadows;
    auto renderer = r.open();
    assets::Zone zone;
    auto floor = panel(0.25f);
    floor.materials[0].frames = {"floor.bmp"};
    zone.terrain.push_back(floor);
    zone.lights.push_back({{0.0f, 0.0f, 2.0f}, {1.0f, 0.8f, 0.6f}, 20.0f});
    const render::ZoneRenderOptions options;
    render::PortableZone scene(renderer, zone, &options);
    REQUIRE(scene.draws_itself());

    render::PointShadows shadows;
    render::LampShadowPlan plan;
    render::SceneLighting lighting{};
    lighting.params.x = 1.0f;
    const glm::vec3 camera(0.0f, -10.0f, 2.0f);
    const auto epoch = renderer.shadow_epoch();
    render::PortableZoneScene frame;
    frame.lighting = &lighting;
    frame.modern = true;
    frame.eye = camera;
    frame.translucent_at = 1;
    for (std::uint32_t step = 0; step < 3; ++step) {
        CAPTURE(step);
        plan.plan(shadows, 8, 256, epoch, zone.lights, camera, 0.1f, render::Daylight{}, 0, lighting);
        REQUIRE(plan.cubes().size() == 1);
        const auto& cube = plan.cubes()[0];
        CHECK(cube.first_face == step * render::kPointShadowFacesPerFrame);
        CHECK(cube.face_count == render::kPointShadowFacesPerFrame);
        CHECK(lighting.point_shadow_params.x == 0.0f); // not built until its sixth face: nothing reads it
        CHECK(plan.entries()[0] == render::kNoLampShadow);
        frame.lamp_cubes = plan.cubes();
        frame.lamp_shadows = plan.entries();
        const auto* z = scene.finish(frame);
        REQUIRE(z);
        REQUIRE(z->lamp_face_count == render::kPointShadowFacesPerFrame);
        for (std::uint32_t f = 0; f < z->lamp_face_count; ++f) {
            CHECK(z->lamp_faces[f].face == cube.first_face + f);
            CHECK(z->lamp_faces[f].cube == cube.slot);
            CHECK(z->lamp_faces[f].clear == 1u);
        }
        plan.built(shadows, scene.lamp_cutouts());
    }
    // Its sixth face drawn: the next frame reads it and draws no cube.
    plan.plan(shadows, 8, 256, epoch, zone.lights, camera, 0.1f, render::Daylight{}, 0, lighting);
    CHECK(plan.cubes().empty());
    CHECK(lighting.point_shadow_params.x == 1.0f);
    CHECK(plan.entries()[0] == 0);
    // Behind the loading screen a new map's cube is drawn whole in one frame.
    shadows.set_all_faces_per_frame(true);
    plan.plan(shadows, 8, 256, epoch + 1, zone.lights, camera, 0.1f, render::Daylight{}, 0, lighting);
    REQUIRE(plan.cubes().size() == 1);
    CHECK(plan.cubes()[0].first_face == 0u);
    CHECK(plan.cubes()[0].face_count == render::kPointShadowFaces);
}

TEST_CASE("Lamp shadow plan: a cutout's refresh is drawn but is no new cube, so the loading screen does not wait for it") {
    std::vector<assets::PointLight> lights{{{0.0f, 0.0f, 2.0f}, {1.0f, 0.8f, 0.6f}, 20.0f}};
    render::PointShadows shadows;
    shadows.set_all_faces_per_frame(true);
    render::LampShadowPlan plan;
    render::SceneLighting lighting{};
    lighting.params.x = 1.0f;
    const glm::vec3 camera(0.0f, -10.0f, 2.0f);
    const std::vector<std::vector<render::ShadowCutout>> cutouts{{{100, 2}}}; // another frame each 100 ms
    plan.plan(shadows, 8, 256, 1, lights, camera, 0.1f, render::Daylight{}, 0, lighting);
    REQUIRE(plan.cubes().size() == 1);
    CHECK(plan.new_cubes() == 1);
    plan.built(shadows, cutouts);
    plan.plan(shadows, 8, 256, 1, lights, camera, 0.1f, render::Daylight{}, 150, lighting);
    REQUIRE(plan.cubes().size() == 1);
    CHECK(plan.cubes()[0].refresh);
    CHECK(plan.new_cubes() == 0);
}

TEST_CASE("Portable renderer zone: a lamp's cube of the zone is drawn once into the module's map, then read") {
    Recorder r;
    r.features |= kDrawsLampShadows;
    auto renderer = r.open();
    REQUIRE(renderer.draws_lamp_shadows());
    assets::Zone zone;
    auto floor = panel(0.25f);
    floor.materials[0].frames = {"floor.bmp"}; // absent from the zone: slot 0 drawn
    zone.terrain.push_back(floor);
    zone.lights.push_back({{0.0f, 0.0f, 2.0f}, {1.0f, 0.8f, 0.6f}, 20.0f}); // above the floor, reaching it
    const render::ZoneRenderOptions options;
    render::PortableZone scene(renderer, zone, &options);
    REQUIRE(scene.draws_itself());
    std::vector<Draw> draws{upload(renderer)};

    render::PointShadows shadows;
    shadows.set_all_faces_per_frame(true); // behind the loading screen: the whole cube in one frame
    render::LampShadowPlan plan;
    render::SceneLighting lighting{};
    lighting.params.x = 1.0f;
    const glm::vec3 camera(0.0f, -10.0f, 2.0f);
    const auto epoch = renderer.shadow_epoch();
    plan.plan(shadows, 8, 256, epoch, zone.lights, camera, 0.1f, render::Daylight{}, 0, lighting);
    CHECK(plan.size() == 256u);
    CHECK(plan.map_cubes() == render::point_shadow_cubes(8));
    REQUIRE(plan.cubes().size() == 1); // the new light's cube of the zone
    CHECK(plan.cubes()[0].light == zone.lights[0].position);
    CHECK(lighting.point_shadow_params.x == 0.0f); // nothing drawn yet: nothing to read
    REQUIRE(plan.entries().size() == 1);
    CHECK(plan.entries()[0] == render::kNoLampShadow);

    render::PortableZoneScene frame;
    frame.lighting = &lighting;
    frame.modern = true;
    frame.eye = camera;
    frame.translucent_at = 1;
    frame.lamp_cubes = plan.cubes();
    frame.lamp_shadows = plan.entries();
    const auto* z = scene.finish(frame);
    REQUIRE(z);
    REQUIRE(z->lamp_face_count == render::kPointShadowFaces);
    for (std::uint32_t f = 0; f < z->lamp_face_count; ++f) {
        const auto& face = z->lamp_faces[f];
        CHECK(face.cube == plan.cubes()[0].slot);
        CHECK(face.face == f);
        CHECK(face.clear == 1u);
    }
    // The floor lies below the light: on the face looking down (-z), none on the one looking up.
    const auto& down = z->lamp_faces[5];
    REQUIRE(down.runs.count >= 1u);
    CHECK(z->lamp_faces[4].runs.count == 0u);
    const auto& run = z->runs[down.runs.first];
    render::ZonePush push;
    std::memcpy(&push, run.push, sizeof(push));
    CHECK(push.tex2.w == 5u);
    CHECK(push.slide == glm::vec4(zone.lights[0].position, zone.lights[0].radius));
    CHECK(push.extra.x == render::kPointShadowFaceScale);

    Effects fx{};
    fx.lamp_size = plan.size();
    fx.lamp_cubes = plan.map_cubes();
    REQUIRE(renderer.present(64, 64, draws, clear, {}, &fx, nullptr, nullptr, nullptr, z));
    REQUIRE(r.zone);
    CHECK(r.zone->lamp_face_count == render::kPointShadowFaces);
    // The host refuses faces without a map, a face past it, and a map of a size Vulkan's would not make.
    Effects none{};
    CHECK_THROWS_AS(renderer.present(64, 64, draws, clear, {}, &none, nullptr, nullptr, nullptr, z),
                    std::invalid_argument);
    Effects small = fx;
    small.lamp_cubes = plan.cubes()[0].slot; // its cube is not among the map's
    CHECK_THROWS_AS(renderer.present(64, 64, draws, clear, {}, &small, nullptr, nullptr, nullptr, z),
                    std::invalid_argument);
    Effects tiny = fx;
    tiny.lamp_size = 64;
    CHECK_THROWS_AS(renderer.present(64, 64, draws, clear, {}, &tiny, nullptr, nullptr, nullptr, z),
                    std::invalid_argument);

    // Drawn: the next frame reads it, draws no cube, and the light's entry names it.
    plan.built(shadows, scene.lamp_cutouts());
    plan.plan(shadows, 8, 256, epoch, zone.lights, camera, 0.1f, render::Daylight{}, 0, lighting);
    CHECK(plan.cubes().empty());
    CHECK(lighting.point_shadow_params.x == 1.0f);
    CHECK(lighting.point_shadow_params.y == doctest::Approx(1.0f / 256.0f));
    CHECK(plan.entries()[0] == 0);
    REQUIRE(plan.shadowed().size() == 1);
    CHECK(plan.shadowed()[0] == 0u);
    frame.lamp_cubes = plan.cubes();
    z = scene.finish(frame);
    REQUIRE(z);
    CHECK(z->lamp_face_count == 0u);

    // A character in the light's reach: the lamp goes live, its cache copied into its live cube, which the scene reads.
    const auto movers = [&](const glm::vec3& light, float radius, std::span<const float> occluder) {
        const glm::vec3 character(5.0f, 0.0f, 0.5f);
        return glm::distance(light, character) < radius &&
               !render::point_shadow_hidden(occluder, light, radius, character, 1.0f);
    };
    plan.plan(shadows, 8, 256, epoch, zone.lights, camera, 0.1f, render::Daylight{}, 0, lighting, movers);
    REQUIRE(plan.live().size() == 1);
    const auto slot = plan.live()[0].slot;
    const auto live = plan.live()[0].cube;
    CHECK(live == shadows.slot_count() + slot);
    CHECK(plan.live()[0].light == zone.lights[0].position);
    REQUIRE(plan.copies().size() == 1);
    CHECK(plan.copies()[0].from == slot);
    CHECK(plan.copies()[0].to == live);
    CHECK(lighting.point_shadow_slot[0].x == static_cast<float>(live * render::kPointShadowFaces));
    frame.lamp_cubes = plan.cubes();
    frame.lamp_live = plan.live();
    z = scene.finish(frame);
    REQUIRE(z);
    CHECK(z->lamp_face_count == 0u); // the zone has no animated parts to draw over the cache
    fx.lamp_copy_count = 1;
    fx.lamp_copies[0] = plan.copies()[0];
    REQUIRE(renderer.present(64, 64, draws, clear, {}, &fx, nullptr, nullptr, nullptr, z));
    // The host refuses a copy past the map, onto itself, or a cube in two copies.
    for (const auto bad : {render::rhi::LampCopy{slot, fx.lamp_cubes}, render::rhi::LampCopy{slot, slot}}) {
        Effects copy = fx;
        copy.lamp_copies[0] = bad;
        CHECK_THROWS_AS(renderer.present(64, 64, draws, clear, {}, &copy, nullptr, nullptr, nullptr, z),
                        std::invalid_argument);
    }
    Effects twice = fx;
    twice.lamp_copy_count = 2;
    twice.lamp_copies[1] = {live, slot + 1};
    CHECK_THROWS_AS(renderer.present(64, 64, draws, clear, {}, &twice, nullptr, nullptr, nullptr, z),
                    std::invalid_argument);
    fx.lamp_copy_count = 0;
    // Nobody near: back to the cache.
    plan.plan(shadows, 8, 256, epoch, zone.lights, camera, 0.1f, render::Daylight{}, 0, lighting,
              [](const glm::vec3&, float, std::span<const float>) { return false; });
    CHECK(plan.live().empty());
    CHECK(plan.copies().empty());
    CHECK(lighting.point_shadow_slot[0].x == static_cast<float>(slot * render::kPointShadowFaces));

    // The cache drawn, it is read back once (Vulkan's read_point_shadow), through the renderer: the module asked for
    // its cube with the drawing's tag, and what it gives back becomes the occluder that hides a character behind it.
    const auto ask = plan.read_ask();
    REQUIRE(ask);
    CHECK(ask->cube == slot);
    CHECK(ask->tag == shadows.slots()[slot].build);
    renderer.ask_lamp_read(ask->cube, ask->tag);
    REQUIRE(renderer.present(64, 64, draws, clear, {}, &fx, nullptr, nullptr, nullptr, z));
    CHECK(r.lamp_asked.ask == 1u);
    CHECK(r.lamp_asked.cube == slot);
    CHECK(r.lamp_asked.tag == ask->tag);
    CHECK_FALSE(renderer.take_lamp_read()); // nothing given back yet
    // Every texel at the lamp's own feet: anything farther is behind the cache everywhere.
    r.lamp_give.assign(std::size_t{render::kPointShadowFaces} * 256 * 256, 64);
    r.lamp_give_tag = ask->tag;
    r.lamp_give_size = 256;
    REQUIRE(renderer.present(64, 64, draws, clear, {}, &fx, nullptr, nullptr, nullptr, z));
    CHECK(r.lamp_asked.ask == 0u); // asked for one present alone
    r.lamp_give.clear();
    const auto read = renderer.take_lamp_read();
    REQUIRE(read);
    CHECK(read->tag == ask->tag);
    REQUIRE(read->texels.size() == std::size_t{render::kPointShadowFaces} * 256 * 256);
    CHECK_FALSE(renderer.take_lamp_read()); // taken once
    plan.read_back(shadows, read->tag, read->size, read->texels);
    CHECK_FALSE(shadows.slots()[slot].occluder.empty());
    plan.plan(shadows, 8, 256, epoch, zone.lights, camera, 0.1f, render::Daylight{}, 0, lighting, movers);
    CHECK_FALSE(plan.read_ask()); // every cache read
    CHECK(plan.live().empty());   // the character is hidden from the lamp: it reads its cache
    // A read of an older drawing is dropped.
    shadows.mark_built(slot);
    plan.read_back(shadows, read->tag, read->size, read->texels);
    CHECK(shadows.slots()[slot].occluder.empty());

    // The light the player carries: a slot of its own and no cache, its cube drawn whole (the zone round it cleared
    // first, its carrier left out) each frame its sphere touches the view, and read like any other.
    render::DynamicShadowLights moving;
    moving.carried = game::LightSource{{0.5f, 0.0f, 1.5f}, {1.0f, 0.9f, 0.7f}, 30.0f};
    moving.carrier = 7;
    const glm::mat4 projection = glm::perspective(glm::radians(60.0f), 1.0f, 1.0f, 1000.0f);
    const glm::mat4 toward = projection * glm::lookAt(camera, glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0, 0, 1));
    plan.plan(shadows, 8, 256, epoch, zone.lights, camera, 0.1f, render::Daylight{}, 0, lighting, {}, moving, &toward);
    REQUIRE(plan.live().size() == 1);
    const auto& carried = plan.live()[0];
    CHECK(carried.moving_light);
    CHECK(carried.cube == shadows.dynamic_cube(0));
    CHECK(carried.skip_spawn == 7u);
    CHECK(carried.light == moving.carried->position);
    CHECK(plan.copies().empty());
    CHECK(lighting.point_shadow_params.x == 2.0f); // the zone light's and the carried light's
    frame.lamp_cubes = plan.cubes();
    frame.lamp_live = plan.live();
    z = scene.finish(frame);
    REQUIRE(z);
    REQUIRE(z->lamp_face_count == render::kPointShadowFaces);
    for (std::uint32_t f = 0; f < z->lamp_face_count; ++f) {
        CHECK(z->lamp_faces[f].cube == carried.cube);
        CHECK(z->lamp_faces[f].clear == 1u);
    }
    REQUIRE(renderer.present(64, 64, draws, clear, {}, &fx, nullptr, nullptr, nullptr, z));
    // A view far off looking away: its cube is left as it is, its entry kept.
    const glm::mat4 away =
        projection * glm::lookAt(glm::vec3(0.0f, -200.0f, 2.0f), glm::vec3(0.0f, -400.0f, 2.0f), glm::vec3(0, 0, 1));
    plan.plan(shadows, 8, 256, epoch, zone.lights, camera, 0.1f, render::Daylight{}, 0, lighting, {}, moving, &away);
    CHECK(plan.live().empty());
    CHECK(lighting.point_shadow_params.x == 2.0f);

    // A map made anew (a new device, a frame not drawn, another size) holds nothing: the cube is drawn again.
    plan.plan(shadows, 8, 256, epoch + 1, zone.lights, camera, 0.1f, render::Daylight{}, 0, lighting);
    CHECK(plan.cubes().size() == 1);
    CHECK(lighting.point_shadow_params.x == 0.0f);
    CHECK(plan.entries()[0] == render::kNoLampShadow);
    plan.built(shadows, {});
    plan.plan(shadows, 8, 512, epoch + 1, zone.lights, camera, 0.1f, render::Daylight{}, 0, lighting);
    CHECK(plan.cubes().size() == 1);
    // No slots (light_shadows 0): no map, no entries.
    plan.plan(shadows, 0, 512, epoch + 1, zone.lights, camera, 0.1f, render::Daylight{}, 0, lighting);
    CHECK(plan.size() == 0u);
    CHECK(plan.map_cubes() == 0u);
    CHECK(plan.cubes().empty());
    CHECK(plan.entries()[0] == render::kNoLampShadow);
    CHECK(plan.shadowed().empty());
}

TEST_CASE("Portable renderer zone: the light grid follows the zone's lights when the fires' lights change") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    auto floor = panel(0.25f);
    floor.materials[0].frames = {"floor.bmp"}; // absent from the zone: slot 0 drawn
    zone.terrain.push_back(floor);
    zone.lights.push_back({{0.0f, 0.0f, 2.0f}, {1.0f, 0.8f, 0.6f}, 20.0f});
    const render::ZoneRenderOptions options;
    render::PortableZone scene(renderer, zone, &options);
    REQUIRE(scene.draws_itself());
    render::SceneLighting lighting{};
    lighting.params.x = 1.0f;
    render::PortableZoneScene frame;
    frame.lighting = &lighting;
    frame.modern = true;
    frame.translucent_at = 1;
    const auto* z = scene.finish(frame);
    REQUIRE(z);
    const auto lights = z->grid[0];
    CHECK(z->lamp_shadow_bytes == sizeof(std::int32_t));
    const auto* lamps = scene.particle_lamps(1.0f);
    REQUIRE(lamps);
    CHECK(lamps->lights.size() == 1);

    // A fire's light joins (assets::refresh_fire_lights): the grid is made again with both, the old one released.
    zone.lights.push_back({{4.0f, 0.0f, 1.0f}, {1.0f, 0.5f, 0.2f}, 15.0f});
    scene.refresh_lights(zone);
    z = scene.finish(frame);
    REQUIRE(z);
    CHECK(z->grid[0].id != lights.id);
    CHECK(z->lamp_shadow_bytes == 2 * sizeof(std::int32_t));
    lamps = scene.particle_lamps(1.0f);
    REQUIRE(lamps);
    CHECK(lamps->lights.size() == 2);
    // The particles' lamp colours made again for both at the same strength (ParticleLight reads one for each light).
    REQUIRE(lamps->linear.size() == 2);
    CHECK(lamps->linear[1].x > lamps->linear[1].z);
    std::vector<Draw> draws{upload(renderer)};
    REQUIRE(renderer.present(64, 64, draws, clear, {}, nullptr, nullptr, nullptr, nullptr, z));
    REQUIRE(r.zone);
    CHECK(r.zone->lamp_shadow_bytes == 2 * sizeof(std::int32_t));
    // Its shadow entries, as a frame gives them, by the lights' numbers.
    const std::array<std::int32_t, 2> entries{render::kNoLampShadow, 0};
    frame.lamp_shadows = entries;
    z = scene.finish(frame);
    REQUIRE(z);
    CHECK(static_cast<const std::int32_t*>(z->lamp_shadows)[1] == 0);
}

TEST_CASE("Portable renderer: a lamp shadow map only for a module that draws one") {
    Recorder r;
    auto renderer = r.open();
    CHECK_FALSE(renderer.draws_lamp_shadows());
    std::array draws{upload(renderer)};
    Effects fx{};
    fx.lamp_size = 256;
    fx.lamp_cubes = 4;
    CHECK_THROWS_AS(renderer.present(64, 64, draws, clear, {}, &fx), std::invalid_argument);
    CHECK(render::lamp_map_number(256, 0) != 0u); // never the number of a map never made
    CHECK(render::lamp_map_number(256, 1) != render::lamp_map_number(256, 2));
    CHECK(render::lamp_map_number(256, 1) != render::lamp_map_number(512, 1));
}

TEST_CASE("Portable renderer zone: Coarse Lamp Light lights the pre-pass's lit runs once more, read by their colour") {
    Recorder r;
    r.abilities = kShadesCoarse;
    auto renderer = r.open();
    CHECK(renderer.shades_coarse());
    assets::Zone zone;
    auto floor = panel(0.25f);
    floor.materials[0].frames = {"floor.bmp"}; // absent from the zone: slot 0 drawn
    zone.terrain.push_back(floor);
    // Lamps whose spheres hold the whole view: each covers the screen, so the lamp light in view pays for the pass.
    for (int i = 0; i < 4; ++i) zone.lights.push_back({glm::vec3(0.0f), glm::vec3(1.0f), 100.0f});
    const render::ZoneRenderOptions options;
    render::PortableZone scene(renderer, zone, &options);
    REQUIRE(scene.draws_itself());
    std::vector<Draw> draws{upload(renderer)};

    render::SceneLighting lighting{};
    lighting.params.x = 1.0f;
    render::PortableZoneScene frame;
    frame.lighting = &lighting;
    frame.eye = glm::vec3(0, 0, -1);
    frame.translucent_at = 1;
    frame.modern = true;
    frame.depth_prepass = true;
    frame.zone_light = render::ZoneLightRate::Quad;
    frame.shades_coarse = true;
    frame.width = frame.height = 64;
    Effects fx{};
    SUBCASE("the light runs after the depth, their readers among the opaque runs") {
        const auto* z = scene.finish(frame);
        REQUIRE(z);
        REQUIRE(z->depth.count == 1);
        REQUIRE(z->opaque.count == 1);
        REQUIRE(z->light.count == 1);
        const auto& light = z->runs[z->light.first];
        const auto& colour = z->runs[z->opaque.first];
        CHECK(light.pass == kZonePassLight);
        CHECK(colour.pass == kZonePassFetched);
        CHECK(light.index_count == colour.index_count);
        CHECK(std::equal(std::begin(light.push), std::end(light.push), std::begin(colour.push)));
        CHECK(z->light_width == 2);
        CHECK(z->light_height == 2);
        REQUIRE(renderer.present(64, 64, draws, clear, {}, &fx, nullptr, nullptr, nullptr, z));
        REQUIRE(r.zone);
        CHECK(r.zone->light.count == 1);
        // The host refuses a light run elsewhere, a reader without a light pass, a light pass without its rate, and
        // one for a module that cannot shade coarsely.
        auto bad = *z;
        auto runs = std::vector<ZoneRun>(z->runs, z->runs + z->run_count);
        bad.runs = runs.data();
        const auto refused = [&] {
            CHECK_THROWS_AS(renderer.present(64, 64, draws, clear, {}, &fx, nullptr, nullptr, nullptr, &bad),
                            std::invalid_argument);
        };
        runs[z->opaque.first].pass = kZonePassLight;
        refused();
        runs[z->opaque.first].pass = kZonePassFetched;
        runs[z->light.first].pass = kZonePassEqual;
        refused();
        runs[z->light.first].pass = kZonePassLight;
        bad.light_width = 0;
        refused();
        bad.light_width = 3;
        refused();
        bad.light_width = 2;
        bad.light = {};
        refused(); // its reader is left
        bad.light = z->light;
        REQUIRE(renderer.present(64, 64, draws, clear, {}, &fx, nullptr, nullptr, nullptr, &bad));
    }
    SUBCASE("none where it cannot run or does not pay") {
        const auto none = [&] {
            const auto* z = scene.finish(frame);
            REQUIRE(z);
            CHECK(z->light.count == 0);
            CHECK(z->light_width == 0);
            CHECK(z->runs[z->opaque.first].pass == kZonePassEqual);
        };
        frame.zone_light = render::ZoneLightRate::Off;
        none();
        frame.zone_light = render::ZoneLightRate::Quad;
        frame.shades_coarse = false;
        none();
        frame.shades_coarse = true;
        frame.samples = 4;
        none();
        frame.samples = 1;
        frame.depth_prepass = false;
        {
            const auto* z = scene.finish(frame);
            REQUIRE(z);
            CHECK(z->light.count == 0);
            CHECK(z->runs[z->opaque.first].pass == 0);
        }
        frame.depth_prepass = true;
        frame.unlit = true; // the full-bright view: nothing lit
        none();
    }
    SUBCASE("a module that cannot shade coarsely is never given it") {
        Recorder plain;
        auto without = plain.open();
        CHECK_FALSE(without.shades_coarse());
        const auto* z = scene.finish(frame);
        REQUIRE(z);
        REQUIRE(z->light.count == 1);
        render::PortableZone other(without, zone, &options);
        std::vector<Draw> plain_draws{upload(without)};
        const auto* planned = other.finish(frame); // the planner trusts the scene's shades_coarse
        REQUIRE(planned);
        REQUIRE(planned->light.count == 1);
        CHECK_THROWS_AS(without.present(64, 64, plain_draws, clear, {}, &fx, nullptr, nullptr, nullptr, planned),
                        std::invalid_argument);
    }
}

TEST_CASE("Portable renderer zone: far Smooth Ground is drawn at its coarser levels, as the Vulkan renderer draws it") {
    Recorder r;
    auto renderer = r.open();
    // Two quads of refined ground in two blocks, each level the same triangles at indices of its own
    // (assets::Zone::draw_terrain_levels).
    assets::Zone zone;
    assets::Mesh ground;
    ground.materials.emplace_back().frames = {"grass.dds"}; // absent from the zone: slot 0 drawn
    for (const float x : {0.0f, 130.0f}) {
        const auto base = static_cast<std::uint32_t>(ground.vertices.size());
        for (glm::vec3 p : {glm::vec3(x, 0, 0), glm::vec3(x + 10, 0, 0), glm::vec3(x + 10, 10, 0), glm::vec3(x, 10, 0)}) {
            assets::Vertex v;
            v.position = p;
            v.normal = {0, 0, 1};
            ground.vertices.push_back(v);
        }
        for (std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) ground.indices.push_back(base + i);
    }
    ground.parts.emplace_back().index_count = static_cast<std::uint32_t>(ground.indices.size());
    zone.terrain = {ground};
    zone.draw_terrain = {ground};
    zone.draw_terrain_source = {{0, 1, 2, 3}};
    zone.draw_terrain_levels.resize(1);
    for (auto& level : zone.draw_terrain_levels[0]) level = {ground.indices, {0, 1, 2, 3}, ground.parts};
    zone.draw_terrain_error = {std::vector<std::array<float, 2>>(4, {0.2f, 0.9f})};
    const render::ZoneRenderOptions options;
    render::PortableZone scene(renderer, zone, &options);
    REQUIRE(scene.draws_itself());

    render::SceneLighting lighting{};
    render::PortableZoneScene frame;
    frame.lighting = &lighting;
    // 5,000 units off, on a picture 2053 pixels high: 0.9 units of error is under a pixel (render/ground_levels.h).
    frame.eye = glm::vec3(70, -5000, 500);
    frame.view_proj = glm::perspective(glm::radians(40.0f), 16.0f / 9.0f, 1.0f, 100000.0f) *
                      glm::lookAt(frame.eye, glm::vec3(70, 5, 0), glm::vec3(0, 0, 1));
    const auto ranges = [&] {
        const auto* z = scene.finish(frame);
        REQUIRE(z);
        std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
        for (std::uint32_t i = 0; i < z->opaque.count; ++i)
            out.emplace_back(z->runs[z->opaque.first + i].first_index, z->runs[z->opaque.first + i].index_count);
        return out;
    };
    const auto indices = [](const auto& runs) {
        std::uint32_t n = 0;
        for (const auto& run : runs) n += run.second;
        return n;
    };
    // No picture height: level 0 everywhere.
    const auto finest = ranges();
    REQUIRE_FALSE(finest.empty());
    CHECK(indices(finest) == 12);
    frame.height = 2053;
    const auto far = ranges();
    CHECK(indices(far) == 12); // the same triangles, from the coarsest level's indices
    CHECK(far != finest);
    frame.height = 0;
    CHECK(ranges() == finest);
}

TEST_CASE("Renderer: the module's GPU passes reach the performance window while it asks, their names kept") {
    Recorder recorder;
    auto renderer = recorder.open();
    const auto pass = [&](std::uint32_t i, const char* name, float ms) {
        std::snprintf(recorder.passes.names[i], GpuPasses::kNameBytes, "%s", name);
        recorder.passes.ms[i] = ms;
    };
    pass(0, "frame start, uploads", 0.25f);
    pass(1, "actors", 2.5f);
    recorder.passes.cpu_ms[1] = 0.125f; // its recording on the module's thread; the frame's start none
    std::snprintf(recorder.prepare.names[0], PrepareSteps::kNameBytes, "%s", "zone");
    recorder.prepare.ms[0] = 0.0625f;
    std::memset(recorder.prepare.names[1], 'y', PrepareSteps::kNameBytes); // no zero: cut at its size
    recorder.prepare.ms[1] = 0.25f;
    std::snprintf(recorder.prepare.names[2], PrepareSteps::kNameBytes, "%s", "idle"); // no time: no row
    recorder.prepare.count = 3;
    recorder.passes.count = 2;
    recorder.passes.serial = 1;
    // Not asked: the module is given no table, and nothing is taken.
    CHECK(renderer.present(4, 4, {}, clear));
    CHECK_FALSE(recorder.timed);
    CHECK(renderer.gpu_sections().empty());
    CHECK(renderer.gpu_sections_serial() == 0);

    renderer.set_gpu_timing(true);
    (void)core::frame_sections::take();
    CHECK(renderer.present(4, 4, {}, clear));
    CHECK(recorder.timed);
    {
        // Each pass's recording as a frame section of its own, a pass recorded in no time left out.
        const auto sections = core::frame_sections::take();
        const auto recorded = [&](std::string_view name) -> std::optional<float> {
            for (const auto& [section, ms] : sections)
                if (name == section) return ms;
            return std::nullopt;
        };
        REQUIRE(recorded("module record: actors"));
        CHECK(*recorded("module record: actors") == 0.125f);
        CHECK_FALSE(recorded("module record: frame start, uploads"));
        // The prepare's parts too, every frame while timed.
        REQUIRE(recorded("module prepare: zone"));
        CHECK(*recorded("module prepare: zone") == 0.0625f);
        CHECK(recorded("module prepare: " + std::string(PrepareSteps::kNameBytes, 'y')));
        CHECK_FALSE(recorded("module prepare: idle"));
    }
    REQUIRE(renderer.gpu_sections().size() == 2);
    CHECK(std::string_view(renderer.gpu_sections()[1].name) == "actors");
    CHECK(renderer.gpu_sections()[1].ms == doctest::Approx(2.5f));
    CHECK(renderer.gpu_sections_serial() == 1);
    const char* actors = renderer.gpu_sections()[1].name;
    // The same table again (no frame read back since): no new frame of sections.
    CHECK(renderer.present(4, 4, {}, clear));
    CHECK(renderer.gpu_sections_serial() == 1);
    // A new one: the same name at the same address, a name without its zero cut at its size, no negative time.
    pass(1, "actors", 3.0f);
    std::memset(recorder.passes.names[2], 'x', GpuPasses::kNameBytes);
    recorder.passes.ms[2] = -1.0f;
    recorder.passes.count = 3;
    recorder.passes.serial = 2;
    CHECK(renderer.present(4, 4, {}, clear));
    CHECK(renderer.gpu_sections_serial() == 2);
    REQUIRE(renderer.gpu_sections().size() == 3);
    CHECK(renderer.gpu_sections()[1].name == actors);
    CHECK(renderer.gpu_sections()[1].ms == doctest::Approx(3.0f));
    CHECK(std::string_view(renderer.gpu_sections()[2].name).size() == GpuPasses::kNameBytes);
    CHECK(renderer.gpu_sections()[2].ms == 0.0f);
    // Off again: the module is given no table.
    renderer.set_gpu_timing(false);
    CHECK(renderer.present(4, 4, {}, clear));
    CHECK_FALSE(recorder.timed);
}

TEST_CASE("Renderer: /debug_gpu_skip's passes, by name, go to the module with every frame until changed") {
    using render::Renderer;
    CHECK(Renderer::gpu_skip_bit("actors") == kSkipActors);
    CHECK(Renderer::gpu_skip_bit("actor_shadows") == kSkipActorShadows);
    CHECK(Renderer::gpu_skip_bit("reflection") == kSkipReflection);
    CHECK(Renderer::gpu_skip_bit("Actors") == 0); // as the command takes them
    CHECK(Renderer::gpu_skip_bit("") == 0);
    // Every switch named once, each its own bit.
    std::uint32_t all = 0;
    for (const auto& [name, bit] : Renderer::gpu_skip_names()) {
        CHECK(std::popcount(bit) == 1);
        CHECK((all & bit) == 0);
        all |= bit;
    }
    CHECK(all == 2047u);

    Recorder recorder;
    auto renderer = recorder.open();
    CHECK(renderer.present(4, 4, {}, clear));
    CHECK(recorder.skip == 0);
    renderer.set_gpu_skip(kSkipActors | kSkipSky);
    CHECK(renderer.gpu_skip() == (kSkipActors | kSkipSky));
    CHECK(renderer.present(4, 4, {}, clear));
    CHECK(recorder.skip == (kSkipActors | kSkipSky));
    CHECK(renderer.present(4, 4, {}, clear));
    CHECK(recorder.skip == (kSkipActors | kSkipSky));
    renderer.set_gpu_skip(0);
    CHECK(renderer.present(4, 4, {}, clear));
    CHECK(recorder.skip == 0);
}

TEST_CASE("Renderer: /debug_framedump asks the module for the next frame alone and writes what it gives") {
    Recorder recorder;
    auto renderer = recorder.open();
    test::ScratchDir scratch("renderer_framedump");
    const auto folder = scratch.path() / "framedump";
    CHECK_FALSE(renderer.dump_pending());
    renderer.dump_note("ignored: no dump pending");
    renderer.dump_next_frame(folder, {"host header"});
    CHECK(renderer.dump_pending());
    renderer.dump_note("frame note");
    CHECK(renderer.present(4, 4, {}, clear));
    CHECK_FALSE(renderer.dump_pending());
    CHECK(recorder.dumps == 1);
    CHECK(renderer.present(4, 4, {}, clear)); // the next frame is not asked
    CHECK(recorder.dumps == 1);
    core::file_writer().flush();
    std::ifstream text_file(folder / "frame.txt", std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(text_file), {}};
    CHECK(text == "host header\nframe note\nmodule line\nimage depth 2 2 depth.f32\n");
    std::ifstream image_file(folder / "depth.f32", std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(image_file), {}};
    REQUIRE(bytes.size() == 4 * sizeof(float));
    float pixels[4];
    std::memcpy(pixels, bytes.data(), sizeof(pixels));
    CHECK(pixels[0] == 1.0f);
    CHECK(pixels[1] == 2.0f);
    CHECK(pixels[2] == 3.0f); // the second row, past the first's unused float
    CHECK(pixels[3] == 4.0f);
}

TEST_CASE("Portable renderer zone: the land round the zone is in the module's runs once it shows") {
    Recorder r;
    auto renderer = r.open();
    assets::Zone zone;
    zone.name = "plain";
    zone.bounds_min = {-1024, -1024, 0};
    zone.bounds_max = {1024, 1024, 0};
    auto& mesh = zone.terrain.emplace_back();
    mesh.vertices.resize(4);
    mesh.vertices[0].position = zone.bounds_min;
    mesh.vertices[1].position = {1024, -1024, 0};
    mesh.vertices[2].position = zone.bounds_max;
    mesh.vertices[3].position = {-1024, 1024, 0};
    for (auto& v : mesh.vertices) v.uv = glm::vec2(v.position) / 64.0f;
    mesh.indices = {0, 1, 2, 2, 3, 0};
    mesh.parts.push_back({0, 6, 0});
    mesh.materials.emplace_back().frames = {"ground.bmp"}; // absent from the zone: slot 0 drawn
    render::ZoneRenderOptions options;
    bool told = false;
    options.land_ready = [&](const std::shared_ptr<const render::HorizonBuild>& land) { told = land != nullptr; };
    render::PortableZone scene(renderer, zone, &options);
    REQUIRE(scene.draws_itself());
    CHECK(told);
    REQUIRE(scene.horizon_build());

    render::SceneLighting lighting{};
    lighting.params.x = 1.0f;
    render::PortableZoneScene frame;
    frame.lighting = &lighting;
    frame.modern = true;
    frame.depth_prepass = true;
    glm::mat4 vp(1.0f); // the whole of the land in view
    vp[0][0] = vp[1][1] = 1.0f / 20000.0f;
    vp[2][2] = 1.0f / 40000.0f;
    vp[3][2] = 0.5f;
    frame.view_proj = vp;
    const auto splatted = [](const auto& z, const auto& range) {
        return std::any_of(z.runs + range.first, z.runs + range.first + range.count, [](const ZoneRun& run) {
            render::ZonePush push;
            std::memcpy(&push, run.push, sizeof(push));
            return (push.tex2.z & render::zone_flags::kLandSplat) != 0u;
        });
    };
    const auto* z = scene.finish(frame);
    REQUIRE(z);
    CHECK(z->opaque.count == 1); // the floor alone
    CHECK(z->depth.count == 1);
    scene.set_distant(true);
    z = scene.finish(frame);
    REQUIRE(z);
    CHECK(z->opaque.count > 1);
    CHECK(z->depth.count > 1);
    CHECK(splatted(*z, z->opaque));
    scene.set_distant(false);
    z = scene.finish(frame);
    REQUIRE(z);
    CHECK(z->opaque.count == 1);
}
