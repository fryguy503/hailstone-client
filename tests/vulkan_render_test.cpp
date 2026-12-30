#include <doctest/doctest.h>

#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>

#include "app/world_objects.h"
#include "assets/sky.h"
#include "assets/zone.h"
#include "assets/zone_fires.h"
#include "core/game_dir.h"
#include "core/file_writer.h"
#include "core/png_write.h"
#include "core/worker_pool.h"
#include "game/view_distance.h"
#include "net/game_connection.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "render/camera.h"
#include "render/cover_map.h"
#include "render/culling.h"
#include "render/sky_renderer.h"
#include "render/target_ring_renderer.h"
#include "render/zone_renderer.h"
#include "render/ambient_probe.h"
#include "render/depth_tiles_pass.h"
#include "render/flora_selection.h"
#include "render/lawn_cull_pass.h"
#include "render/zone_visibility.h"
#include "scoped_env.h"
#include "scratch_dir.h"
#include "ui/imgui_layer.h"
#include "ui/imgui_vk_textures.h"
#include "ui/lua/lua_host.h"

namespace {

// Only the test's render() call sees this replacement for volk's entry point. Maps before the selected
// failure go through to the real driver, including the vertex buffer when the index map fails.
struct FailUpload {
    static inline PFN_vkMapMemory real_map;
    static inline int remaining;

    static VKAPI_ATTR VkResult VKAPI_CALL map(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
                                             VkDeviceSize size, VkMemoryMapFlags flags, void** p) {
        if (--remaining == 0) return VK_ERROR_MEMORY_MAP_FAILED;
        return real_map(device, memory, offset, size, flags, p);
    }
    explicit FailUpload(int nth) {
        remaining = nth;
        real_map = std::exchange(vkMapMemory, &map);
    }
    ~FailUpload() { vkMapMemory = real_map; }
};

struct FailObjectView {
    static VKAPI_ATTR VkResult VKAPI_CALL fail(VkDevice, const VkImageViewCreateInfo*, const VkAllocationCallbacks*,
                                                VkImageView*) {
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    PFN_vkCreateImageView original = std::exchange(vkCreateImageView, &fail);
    ~FailObjectView() { vkCreateImageView = original; }
};

struct FailObjectSubmit {
    static VKAPI_ATTR VkResult VKAPI_CALL fail(VkQueue, std::uint32_t, const VkSubmitInfo2*, VkFence) {
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    PFN_vkQueueSubmit2 original = std::exchange(vkQueueSubmit2, &fail);
    ~FailObjectSubmit() { vkQueueSubmit2 = original; }
};

} // namespace

using namespace hailstone;

// The queries as a device takes them: the validation layer sees them made, reset, used and read.
TEST_CASE("Vulkan frame dump: the GPU's counts of a frame are written once it is done"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 320;
    desc.height = 240;
    platform::Window window(desc);
    render::VkContext vk(window, true);
    vk.set_scene_options({}, std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir scratch("vulkan_frame_dump_gpu");
    vk.dump_next_frame(scratch.path(), {"zone testzone"});
    int counted = -1;
    for (unsigned i = 0; i <= render::VkContext::kFramesInFlight; ++i) {
        REQUIRE(window.poll_events());
        auto frame = vk.begin_frame_commands();
        REQUIRE(frame);
        CHECK(vk.frame_dump().recording() == (i == 0));
        vk.begin_scene(*frame, glm::vec4(0));
        if (i == 0) {
            counted = vk.frame_dump().begin_draw(frame->cmd, "nothing drawn");
            vk.frame_dump().end_draw(frame->cmd, counted);
        }
        REQUIRE(vk.end_frame(*frame).submitted);
    }
    core::file_writer().flush();
    std::ifstream in(scratch.path() / "frame.txt", std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    CHECK(text.starts_with("zone testzone\n"));
    if (counted >= 0) // else a GPU without the queries
        CHECK(text.find("counts nothing drawn: vertices 0 triangles 0 vertex shader 0 clipping in 0 out 0 pixels 0\n") !=
              std::string::npos);
}

// The objects' solid pipelines (tile_part::kSolidShaders) are another way to the same pixels. Needs the shaders as below;
// a GPU of the usual kind draws for tile memory only when told to (render/gpu_fallbacks.h).
TEST_CASE("Vulkan renderer: objects drawn for tile memory look as they always do"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScopedEnv forced("HAILSTONE_GPU_FALLBACKS", "tile-memory");
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 320;
    desc.height = 240;
    platform::Window window(desc);
    render::VkContext vk(window, true);
    if (!vk.caps().tile_memory) return; // no layer from the vertex stage on this GPU
    render::SceneOptions options;
    options.shadow_size = 512;
    options.light_shadows = 0;
    options.modern_lighting = true;
    SUBCASE("four samples") { options.msaa = 4; }
    SUBCASE("one sample") { options.msaa = 1; }
    vk.set_scene_options(options, shaders);
    render::ObjectRenderer renderer(vk, shaders);
    // A solid door behind a cut-out one: the front's holes show the back, its texels the front.
    const auto read = [](std::string_view name) -> std::optional<std::vector<std::byte>> {
        std::vector<std::byte> pixels(16 * 16 * 4, std::byte{0xff});
        for (std::size_t i = 0; i < 16 * 16; ++i) {
            const bool hole = name == "grate.png" && ((i / 4) % 2 != 0);
            pixels[i * 4 + (name == "grate.png" ? 2 : 0)] = static_cast<std::byte>(40 + i % 16 * 8);
            if (hole) pixels[i * 4 + 3] = std::byte{0};
        }
        const auto png = encode_png_rgba(pixels, 16, 16);
        const auto bytes = std::as_bytes(std::span(png));
        return std::vector<std::byte>(bytes.begin(), bytes.end());
    };
    const auto door = [&](const char* texture, assets::BlendMode blend, float z, float turn) {
        assets::Mesh mesh;
        mesh.vertices = {{{-0.7f, -0.6f, z}}, {{0.6f, -0.7f + turn, z}}, {{0.7f, 0.6f, z}}, {{-0.6f + turn, 0.7f, z}}};
        for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
            mesh.vertices[i].normal = {0, 0, 1};
            mesh.vertices[i].uv = {i == 1 || i == 2 ? 1.0f : 0.0f, i >= 2 ? 1.0f : 0.0f};
        }
        mesh.indices = {0, 1, 2, 0, 2, 3};
        mesh.parts.push_back({0, 6, 0});
        auto& material = mesh.materials.emplace_back();
        material.frames = {texture};
        material.blend = blend;
        material.two_sided = true;
        return renderer.add_model(std::move(mesh), read);
    };
    const int solid = door("door.png", assets::BlendMode::Opaque, 0.4f, 0.2f);
    const int grate = door("grate.png", assets::BlendMode::Masked, 0.6f, 0.0f); // reversed depth: nearer
    render::SceneLighting lighting;
    lighting.params.x = 1.0f;
    lighting.light = {1.0f, 1.0f, 1.0f, 0.0f};
    lighting.shadow_params = {1.0f, 1.0f / 512.0f, 0.0f, 0.0f};
    for (auto& cascade : lighting.shadow_view_proj) cascade = glm::mat4(1.0f);
    const auto draw = [&](std::vector<int> models, std::uint32_t parts_off) {
        options.tile_parts_off = parts_off;
        vk.set_scene_options(options, shaders);
        std::vector<render::ObjectRenderer::Instance> instances;
        for (const int model : models) instances.push_back(render::ObjectRenderer::Instance{model});
        std::vector<std::byte> rgba;
        // Twice: the textures of the first frame may still be on their way.
        for (int i = 0; i < 2; ++i) {
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            renderer.set_lighting(lighting);
            renderer.prepare(*frame, instances);
            vk.begin_shadow_cascade(*frame, 0);
            renderer.draw_shadow(*frame, 0);
            vk.end_shadow_cascade(*frame);
            vk.begin_scene(*frame, glm::vec4(0.0f, 0.5f, 0.0f, 1.0f));
            renderer.draw_prepared(*frame, glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 1.0f), {});
            REQUIRE(vk.request_frame([&](std::vector<std::byte> pixels, std::uint32_t, std::uint32_t) {
                rgba = std::move(pixels);
            }));
            REQUIRE(vk.end_frame(*frame).submitted);
        }
        return rgba;
    };
    const auto usual = draw({solid, grate}, render::tile_part::kAll);
    const auto differ = [&](const std::vector<std::byte>& other) {
        REQUIRE(other.size() == usual.size());
        // The dither moves with the frame: a step of it is no difference.
        std::size_t pixels = 0;
        for (std::size_t i = 0; i < usual.size(); i += 4)
            for (std::size_t c = 0; c < 3; ++c)
                if (std::abs(std::to_integer<int>(usual[i + c]) - std::to_integer<int>(other[i + c])) > 2) {
                    ++pixels;
                    break;
                }
        return pixels;
    };
    CHECK(differ(draw({solid, grate}, render::tile_part::kAll)) == 0);
    CHECK(differ(draw({solid, grate}, 0)) == 0);
    // Whichever order they are given in, the solid door is behind the grate.
    CHECK(differ(draw({grate, solid}, 0)) == 0);
    // Both doors are in the picture.
    CHECK(differ(draw({solid}, 0)) > 1000);
    CHECK(differ(draw({grate}, 0)) > 1000);
    CHECK_FALSE(vk.device_lost());
}

// SMAA goes on without its calm distance where that cannot be made, with only a line in the log: a descriptor pool too
// small for its sets went unseen that way.
TEST_CASE("Vulkan renderer: SMAA comes with its calm distance"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 320;
    desc.height = 240;
    platform::Window window(desc);
    render::VkContext vk(window, true);
    render::SceneOptions options;
    options.shadow_size = 512;
    options.light_shadows = 0;
    options.modern_lighting = true;
    options.msaa = 1;
    options.smaa = render::SmaaPreset::High;
    vk.set_scene_options(options, shaders);
    CHECK(vk.far_steady() == !vk.caps().tile_memory); // left out where the scene is drawn for tile memory
    const render::FlyCamera camera;
    const glm::vec4 clear(0.0f, 0.5f, 0.0f, 1.0f);
    std::vector<std::byte> pixels;
    // The history skips the near pixels with the distance blur off and on; its taps rebuild the skipped texels.
    // The zone's edge blur reads the history by plain sampling at every pixel, so it takes the old path,
    // which keeps every pixel.
    for (const bool blur : {false, true}) {
        options.distance_blur = blur;
        vk.set_scene_options(options, shaders);
        for (const bool edge_blur : {false, true}) {
            for (int i = 0; i < 6; ++i) { // both of its pictures written and read
                if (edge_blur) vk.set_zone_post_effects({0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f}, 0);
                REQUIRE(window.poll_events());
                auto frame = vk.begin_frame_commands();
                REQUIRE(frame);
                vk.set_ao_view(camera.ao_view(desc.width, desc.height, 1000.0f));
                vk.set_temporal_view(camera.view(), camera.projection(desc.width, desc.height, 1000.0f));
                vk.begin_scene(*frame, clear);
                REQUIRE(vk.request_frame([&](std::vector<std::byte> rgba, std::uint32_t, std::uint32_t) {
                    pixels = std::move(rgba);
                }));
                REQUIRE(vk.end_frame(*frame).submitted);
                CHECK_FALSE(pixels.empty());
                CHECK_FALSE(vk.device_lost());
            }
        }
    }
    CHECK_FALSE(vk.device_lost());
    options.far_steady = false;
    vk.set_scene_options(options, shaders);
    CHECK_FALSE(vk.far_steady());
}

// Opt in with HAILSTONE_TEST_SHADER_DIR pointing at the built client's shaders. No game files or server needed.
TEST_CASE("Vulkan renderer: zone changes, failed UI uploads and simulated device loss"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir data("object_renderer");
    struct ResetPaths {
        ~ResetPaths() { platform::set_data_dir_for_tests({}); }
    } reset;
    platform::set_data_dir_for_tests(data.path());
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 320;
    desc.height = 240;
    platform::Window window(desc);
    render::VkContext vk(window, true);
    render::SceneOptions options;
    options.shadow_size = 512;
    options.light_shadows = 0;
    vk.set_scene_options(options, shaders);
    SUBCASE("Target rings stay on the ground under a level character surface") {
        render::TargetRingView view;
        view.camera = {0, 0, 10};
        view.forward = {0, 0, -1};
        view.view_proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 4.0f / 3.0f, view.far_plane, view.near_plane)
                         * glm::lookAtRH(view.camera, glm::vec3(0), glm::vec3(0, 1, 0));
        for (const std::uint32_t msaa : {1u, 4u}) {
            options.msaa = msaa;
            vk.set_scene_options(options, shaders);
            if (msaa > 1 && vk.scene_samples() == 1) continue;
            render::TargetRingRenderer renderer(vk, shaders);
            const auto capture = [&](bool character, float xray) {
                REQUIRE(window.poll_events());
                auto frame = vk.begin_frame_commands();
                REQUIRE(frame);
                vk.begin_scene(*frame, glm::vec4(0, 0, 0, 1));
                // Directly overhead, both flat surfaces would pass the decal's slope and height checks.
                const auto surface = [&](float z) {
                    const auto clip = view.view_proj * glm::vec4(0, 0, z, 1);
                    VkClearAttachment depth{};
                    depth.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
                    depth.clearValue.depthStencil.depth = clip.z / clip.w;
                    const VkClearRect rect{{{0, 0}, frame->extent}, 0, 1};
                    vkCmdClearAttachments(frame->cmd, 1, &depth, 1, &rect);
                };
                surface(0.0f);
                REQUIRE(vk.begin_depth_projectors(*frame));
                if (character) surface(1.0f);
                render::TargetRing ring;
                ring.feet.x = -ring.radius; // the band crosses the centre pixel
                ring.xray = xray;
                render::TargetRingBatch batch;
                batch.add(ring);
                renderer.draw(*frame, view, batch);
                vk.begin_translucent(*frame, false);
                unsigned red = 0;
                REQUIRE(vk.request_frame([&](std::vector<std::byte> pixels, std::uint32_t w, std::uint32_t h) {
                    red = std::to_integer<unsigned>(pixels.at((std::size_t{h / 2} * w + w / 2) * 4));
                }));
                REQUIRE(vk.end_frame(*frame).submitted);
                return red;
            };
            const auto ground = capture(false, 0.0f);
            const auto hidden = capture(true, 0.0f);
            const auto faint = capture(true, 0.2f);
            CHECK(hidden < 5);
            CHECK(faint > hidden);
            CHECK(faint < ground);
        }
    }
    SUBCASE("Scene colour resolved at a split matches resolving it at the scene's end") {
        options.msaa = 4;
        options.modern_lighting = true;
        options.dither = false;
        vk.set_scene_options(options, shaders);
        if (vk.scene_samples() == 1) return;
        // Paints a vertical band of the open scene rendering one linear colour.
        const auto band = [](VkCommandBuffer cmd, VkExtent2D extent, std::uint32_t x, std::uint32_t width, float r,
                             float g, float b) {
            VkClearAttachment attachment{};
            attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            attachment.colorAttachment = 0;
            attachment.clearValue.color.float32[0] = r;
            attachment.clearValue.color.float32[1] = g;
            attachment.clearValue.color.float32[2] = b;
            attachment.clearValue.color.float32[3] = 1.0f;
            const VkClearRect rect{{{static_cast<std::int32_t>(x), 0}, {width, extent.height}}, 0, 1};
            vkCmdClearAttachments(cmd, 1, &attachment, 1, &rect);
        };
        enum class Split { None, TranslucentDepth, TranslucentColor, Projectors };
        using Point = std::array<unsigned, 4>;
        using Points = std::array<Point, 3>;
        const auto capture = [&](Split split, bool late = true) {
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            if (split == Split::TranslucentColor) vk.set_water_copy(true);
            if (!late) vk.expect_late_depth(false);
            vk.begin_scene(*frame, glm::vec4(0.5f, 0.5f, 0.5f, 1.0f));
            // Left half before the split, far-right quarter after it: both must show in the final resolved colour.
            const VkExtent2D extent = frame->extent;
            band(frame->cmd, extent, 0, extent.width / 2, 0.25f, 0.1f, 0.05f);
            switch (split) {
                case Split::None: break;
                case Split::TranslucentDepth: vk.begin_translucent(*frame, false); break;
                case Split::TranslucentColor: vk.begin_translucent(*frame, true); break;
                case Split::Projectors:
                    REQUIRE(vk.begin_depth_projectors(*frame));
                    vk.begin_translucent(*frame, false);
                    break;
            }
            band(frame->cmd, extent, extent.width * 3 / 4, extent.width - extent.width * 3 / 4, 0.6f, 0.4f, 0.9f);
            Points points{};
            REQUIRE(vk.request_frame([&](std::vector<std::byte> pixels, std::uint32_t w, std::uint32_t h) {
                const std::array<std::uint32_t, 3> xs{w / 4, w * 5 / 8, w * 7 / 8};
                for (std::size_t i = 0; i < xs.size(); ++i) {
                    const std::size_t at = (std::size_t{h / 2} * w + xs[i]) * 4;
                    REQUIRE(pixels.size() > at + 3);
                    for (std::size_t c = 0; c < 4; ++c) points[i][c] = std::to_integer<unsigned>(pixels[at + c]);
                }
            }));
            REQUIRE(vk.end_frame(*frame).submitted);
            return points;
        };
        const Points none = capture(Split::None);
        CHECK(capture(Split::TranslucentDepth) == none);
        CHECK(capture(Split::TranslucentColor) == none);
        CHECK(capture(Split::Projectors) == none);
        CHECK(none[0] != none[1]);
        CHECK(none[1] != none[2]);
        CHECK(none[0] != none[2]);
        const Points none_no_late = capture(Split::None, false);
        const Points depth_no_late = capture(Split::TranslucentDepth, false);
        const Points color_no_late = capture(Split::TranslucentColor, false);
        const Points projectors_no_late = capture(Split::Projectors, false);
        CHECK(none_no_late == none);
        CHECK(depth_no_late == none_no_late);
        CHECK(color_no_late == none_no_late);
        CHECK(projectors_no_late == none_no_late);
        options.modern_lighting = false;
        vk.set_scene_options(options, shaders);
        const Points classic_none = capture(Split::None);
        CHECK(capture(Split::TranslucentDepth) == classic_none);
    }
    SUBCASE("Classic multisampled scene depth is resolved when the overlay reads it") {
        options.msaa = 4;
        options.modern_lighting = false;
        options.dither = false;
        vk.set_scene_options(options, shaders);
        if (vk.scene_samples() == 1) return;
        auto layer = std::make_unique<ui::ImGuiLayer>(window, vk);
        ui::init_imgui_textures(vk.device());
        const VkDescriptorSet depth_set =
            ui::add_imgui_texture(vk.overlay_depth_view(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        REQUIRE(depth_set != VK_NULL_HANDLE);
        // Reads a pixel through the overlay's depth image: the stronger the red channel, the larger the depth.
        const auto capture = [&](bool projectors, float first_depth, float last_depth) {
            REQUIRE(window.poll_events());
            layer->new_frame();
            layer->start_live_overlays(true);
            ImGui::GetBackgroundDrawList()->AddImage(
                reinterpret_cast<ImTextureID>(depth_set), ImVec2(0.0f, 0.0f),
                ImVec2(ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y));
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            vk.begin_scene(*frame, glm::vec4(0, 0, 0, 1));
            const auto clear = [&](float depth) {
                VkClearAttachment attachment{};
                attachment.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
                attachment.clearValue.depthStencil.depth = depth;
                const VkClearRect rect{{{0, 0}, frame->extent}, 0, 1};
                vkCmdClearAttachments(frame->cmd, 1, &attachment, 1, &rect);
            };
            clear(first_depth);
            if (projectors) REQUIRE(vk.begin_depth_projectors(*frame));
            clear(last_depth);
            unsigned red = 0;
            REQUIRE(vk.request_frame([&](std::vector<std::byte> pixels, std::uint32_t w, std::uint32_t h) {
                const std::size_t at = (std::size_t{h / 2} * w + w / 2) * 4;
                REQUIRE(pixels.size() > at + 3);
                red = std::to_integer<unsigned>(pixels[at]);
            }));
            layer->render(*frame, true);
            REQUIRE(vk.end_frame(*frame).submitted);
            return red;
        };
        const unsigned low = capture(false, 0.2f, 0.2f);
        const unsigned high = capture(false, 0.6f, 0.6f);
        CHECK(low > 0);
        CHECK(high > low);
        const unsigned split_low = capture(true, 0.2f, 0.2f);
        const unsigned split_high = capture(true, 0.2f, 0.6f);
        CHECK(split_high > split_low);
        CHECK(split_high > low);
        vk.wait_idle();
        ui::remove_imgui_texture(depth_set);
        layer.reset();
    }
    SUBCASE("Queued JPEG metadata and immediate frame callbacks survive interleaved captures") {
        REQUIRE(vk.can_screenshot());
        const auto draw = [&] {
            REQUIRE(window.poll_events());
            const auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            vk.begin_scene(*frame, glm::vec4(0.25f, 0.5f, 0.75f, 1.0f));
            REQUIRE(vk.end_frame(*frame).submitted);
        };
        const auto first = data.path() / "first.JpEg";
        const auto second = data.path() / "second.jpg";
        REQUIRE(vk.request_screenshot(first, 0, render::VkContext::ScreenshotMode::File, "first metadata"));
        draw();
        REQUIRE(vk.request_screenshot(second, 0, render::VkContext::ScreenshotMode::File, "second metadata"));
        draw();
        bool called = false, returned = false;
        vk.screenshot_generated(true);
        REQUIRE(vk.request_frame([&](std::vector<std::byte> rgba, std::uint32_t width, std::uint32_t height) {
            CHECK_FALSE(returned);
            CHECK_FALSE(called);
            called = true;
            CHECK(width == 160);
            CHECK(height == 120);
            REQUIRE(rgba.size() == std::size_t{width} * height * 4);
            for (std::size_t i = 3; i < rgba.size(); i += 4) REQUIRE(rgba[i] == std::byte{0xff});
        }, 160));
        draw();
        returned = true;
        REQUIRE(called);
        REQUIRE(vk.wait_idle());
        for (const auto& path : {first, second}) {
            core::file_writer().settle(path);
            std::ifstream file(path, std::ios::binary);
            const std::string bytes((std::istreambuf_iterator<char>(file)), {});
            REQUIRE(bytes.size() > 2);
            CHECK(static_cast<unsigned char>(bytes[0]) == 0xff);
            CHECK(static_cast<unsigned char>(bytes[1]) == 0xd8);
            CHECK((bytes.find("first metadata") != std::string::npos) == (path == first));
            CHECK((bytes.find("second metadata") != std::string::npos) == (path == second));
        }
        draw();
        CHECK(called);
    }
    SUBCASE("Only real shadow casters wake lamps and only solid parts invalidate weather cover") {
        using Object = render::ObjectRenderer;
        Object renderer(vk, shaders);
        render::SceneLighting lighting;
        render::set_cover(lighting, render::fit_cover_map(glm::vec3(0), vk.shadow_size()), true, false);
        renderer.set_lighting(lighting);
        assets::Mesh mesh;
        mesh.vertices = {{{-0.5f, -0.5f, 0}}, {{0.5f, -0.5f, 0}}, {{0, 0.5f, 0}}};
        mesh.indices = {0, 1, 2};
        mesh.parts.push_back({0, 3, 0});
        mesh.materials.emplace_back().frames = {"panel.png"};
        const int solid = renderer.add_model(mesh, {});
        mesh.materials.front().blend = assets::BlendMode::Masked;
        const int cutout = renderer.add_model(mesh, {});
        mesh.materials.emplace_back().frames = {"solid.png"};
        mesh.parts.push_back({0, 3, 1});
        const int mixed = renderer.add_model(mesh, {});
        const auto cover = [&](std::span<const Object::Instance> instances) {
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            renderer.prepare(*frame, instances);
            vk.begin_scene(*frame, glm::vec4(0));
            REQUIRE(vk.end_frame(*frame).submitted);
            return renderer.cover_signature();
        };
        const auto prepare = [&](int model, float x, Object::PlacementPreview preview = Object::PlacementPreview::None) {
            Object::Instance item{model};
            item.placement_preview = preview;
            item.transform[3].x = x;
            return cover(std::span(&item, 1));
        };
        const auto empty = prepare(-1, 0);
        for (auto preview : {Object::PlacementPreview::Allowed, Object::PlacementPreview::Blocked}) {
            CHECK(prepare(solid, 0, preview) == empty);
            CHECK(prepare(solid, 1, preview) == empty);
            CHECK_FALSE(renderer.any_in_reach(glm::vec3(0), 10.0f));
        }
        CHECK(prepare(cutout, 0) == empty);
        CHECK(prepare(cutout, 1) == empty);
        CHECK(renderer.any_in_reach(glm::vec3(0), 10.0f));
        for (int model : {solid, mixed}) {
            const auto still = prepare(model, 0);
            CHECK(still != empty);
            CHECK(prepare(model, 0) == still);
            CHECK(prepare(model, 1) != still);
            CHECK(renderer.any_in_reach(glm::vec3(0), 10.0f));
        }
        std::array pair{Object::Instance{solid}, Object::Instance{mixed}};
        pair[1].transform[3].x = 1.0f;
        const auto both = cover(pair);
        std::swap(pair[0], pair[1]);
        CHECK(cover(pair) == both);
        for (int n = 0; n < 12; ++n) renderer.add_model(mesh, {});
        CHECK(cover(pair) == both);
        std::swap(pair[0].transform, pair[1].transform);
        CHECK(cover(pair) != both);
        pair[0] = pair[1];
        const auto duplicate = cover(pair);
        CHECK(duplicate != empty);
        CHECK(duplicate != prepare(solid, 1));

        mesh.materials[1].name = "FIRE1_MDF";
        const int fire = renderer.add_model(mesh, {});
        for (auto preview : {Object::PlacementPreview::Allowed, Object::PlacementPreview::Blocked,
                             Object::PlacementPreview::None}) {
            prepare(fire, 0, preview);
            std::vector<assets::ZoneFire> flames;
            renderer.prepared_fires(flames);
            REQUIRE(flames.size() == 1);
            const auto lamps = assets::moving_fire_lights(flames, {}, {}, 100, 1);
            CHECK(lamps.size() == (preview == Object::PlacementPreview::None ? 1u : 0u));
        }
        REQUIRE(vk.wait_idle());
    }
    SUBCASE("ImGui retries an interrupted atlas, vertex or index upload before reusing the HUD") {
        auto layer = std::make_unique<ui::ImGuiLayer>(window, vk);
        REQUIRE(vk.hud_cache_supported());
        const auto draw = [&](int fail_at) {
            REQUIRE(window.poll_events());
            layer->new_frame();
            layer->start_live_overlays(true);
            ImGui::GetBackgroundDrawList()->AddText({20, 20}, IM_COL32_WHITE, "Upload test");
            const auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            vk.begin_scene(*frame, glm::vec4(0.0f));
            if (fail_at) {
                FailUpload failure(fail_at);
                layer->render(*frame, true);
                CHECK(FailUpload::remaining == 0);
            } else {
                layer->render(*frame, true);
            }
            REQUIRE(vk.end_frame(*frame).submitted);
            CHECK(vk.hud_cache_valid() == (fail_at == 0));
            CHECK_FALSE(vk.device_lost());
        };
        draw(1); // new font atlas
        draw(0);
        draw(1); // vertex buffer
        draw(0);
        draw(2); // index buffer
        draw(0);
        layer.reset();
        CHECK(ui::ui_font(1) == nullptr);
        CHECK(ui::chat_font(0) == nullptr);
        CHECK(ui::plate_font() == nullptr);
    }
    SUBCASE("Stock world models keep companion effects and bind-pose geometry through alternate lookups") {
        const auto* dir = std::getenv("EQ_GAME_DIR");
        if (!dir || !*dir) return;
        GameDir game(dir);
        if (!game.find("tradeskill_objects.eqg") || !game.find("bazaar_assets.txt") ||
            !game.find("Resources/OnDemandResources.txt")) return;
        assets::Zone zone;
        app::WorldObjects objects(vk, game, shaders);
        game::Missile missile;
        missile.has_actor = true;
        missile.serial = 1;
        const auto request = [&](const char* name) {
            missile.packet.model = name;
            const bool cold = objects.renderer()->model_count() == 0;
            objects.set_missiles({missile}, {});
            if (cold) CHECK(objects.missile_actors().empty());
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            objects.prepare(*frame);
            vk.begin_scene(*frame, glm::vec4(0.0f));
            REQUIRE(vk.end_frame(*frame).submitted);
            return objects.renderer()->model_count();
        };
        // Isolate the archive list from zone geometry. Kurn uses the on-demand table, Bazaar preloads the EQG.
        for (const char* name : {"kurn", "bazaar"}) {
            zone.name = name;
            objects.set_zone(&zone, nullptr);
            REQUIRE(request("IT10804_ACTORDEF") == 1);
            REQUIRE(objects.missile_actors().size() == 1);
            CHECK(request("it10804") == 1);
            REQUIRE(objects.missile_actors().size() == 1);
            if (game.find("gbn.eqg") && game.find("kbd.eqg")) {
                CHECK(request("GBN") == 2);
                CHECK(request("KBD") == 3); // distinct EQGS meshes, never the shared fallback
            }
        }

        auto offline = std::make_unique<net::GameConnection>(game);
        auto& doors = const_cast<std::vector<game::Door>&>(offline->doors());
        auto& door = doors.emplace_back();
        door.id = 42;
        door.name = "IT10804";
        objects.set_zone(&zone, nullptr);
        objects.update(*offline, nullptr);
        const glm::vec3 at(-15.0f, 0.0f, 0.0f);
        CHECK_FALSE(objects.nearest_door(at, 0.0f, 40.0f));
        CHECK(objects.object_actors().empty());
        REQUIRE(window.poll_events());
        auto frame = vk.begin_frame_commands();
        REQUIRE(frame);
        objects.prepare(*frame);
        vk.begin_scene(*frame, glm::vec4(0.0f));
        REQUIRE(vk.end_frame(*frame).submitted);
        CHECK(objects.nearest_door(at, 0.0f, 40.0f) == 42);
        CHECK(objects.object_actors().size() == 1);
    }
    SUBCASE("Streaming prioritizes visible objects and publishes at most two ready models per frame") {
        core::WorkerPool worker(1), stalled(1);
        struct RestorePool {
            core::WorkerPool* previous = core::workers();
            ~RestorePool() { core::set_workers(previous); }
        } restore;
        core::set_workers(&worker);
        // A single worker and a FIFO marker let us check exact frame boundaries without sleeping.
        std::vector<std::string> reads;
        bool read_on_frame = false;
        render::ObjectRenderer renderer(vk, shaders);
        assets::Mesh mesh;
        mesh.vertices = {{{-0.5f, -0.5f, 0.5f}}, {{0.5f, -0.5f, 0.5f}}, {{0.0f, 0.5f, 0.5f}}};
        mesh.indices = {0, 1, 2};
        mesh.parts.push_back({0, 3, 0});
        mesh.materials.emplace_back();
        const auto read = [&](std::string_view name) -> std::optional<std::vector<std::byte>> {
            read_on_frame |= !core::WorkerPool::on_worker();
            reads.emplace_back(name);
            if (name == "5.png") throw std::runtime_error("unavailable texture");
            return std::nullopt;
        };
        std::array<render::ObjectRenderer::Instance, 6> instances;
        for (int i = 0; i < 6; ++i) {
            mesh.materials.front().frames = {std::to_string(i) + ".png"};
            REQUIRE(renderer.stream_model(mesh, read, 1.0f) == i);
            auto& instance = instances[static_cast<std::size_t>(i)];
            instance.model = i;
            if (i != 5) instance.transform[3].x = 100.0f;
        }
        CHECK(reads.empty());
        const glm::mat4 vp(1.0f);
        auto active = std::span<const render::ObjectRenderer::Instance>(instances);
        const auto step = [&](bool drain = true) {
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            renderer.prepare(*frame, active, &vp);
            vk.begin_scene(*frame, glm::vec4(0.0f));
            renderer.draw_prepared(*frame, vp, glm::vec3(0.0f), {});
            REQUIRE(vk.end_frame(*frame).submitted);
            if (!drain) return;
            std::promise<void> marker;
            auto done = marker.get_future();
            auto task = worker.run([&] { marker.set_value(); });
            done.wait();
            task.wait();
        };
        step();
        REQUIRE(reads.size() == 4);
        CHECK(reads.front() == "5.png");
        CHECK(renderer.visible_pending() == 1);
        CHECK_FALSE(renderer.any_in_reach(glm::vec3(0.0f), 2.0f));
        for (std::size_t remaining : {4u, 2u, 0u}) {
            step();
            CHECK(renderer.pending_count() == remaining);
            CHECK(renderer.visible_pending() == 0);
            CHECK(renderer.any_in_reach(glm::vec3(0.0f), 2.0f));
        }
        CHECK(reads.size() == 6);
        CHECK_FALSE(read_on_frame);
        renderer.clear_models();
        // A failed read of 5.png in one archive cannot reserve its name in the other. Share within each.
        reads.clear();
        for (int i = 0; i < 6; ++i) {
            mesh.materials.front().item_archive = std::make_shared<const std::string>(i == 5 ? "a.eqg" : "b.eqg");
            REQUIRE(renderer.stream_model(mesh, read, 1.0f) == i);
        }
        step();
        CHECK(reads.size() == 2);
        active = {};
        step();
        step();
        CHECK(renderer.pending_count() == 6);
        CHECK(renderer.visible_pending() == 0);
        CHECK(reads.size() == 2);
        active = instances;
        instances[2].transform[3].x = 0.0f;
        instances[2].transient = true;
        step();
        CHECK(renderer.drawable(0)); // the b.eqg producer, needed even after the camera turns
        CHECK(renderer.drawable(2));
        CHECK_FALSE(renderer.drawable(5));
        step();
        CHECK(renderer.drawable(5));
        renderer.clear_models();

        // Both urgent cases can jump a visible backlog, including at upload time.
        reads.clear();
        for (int i = 0; i < 6; ++i) {
            mesh.materials.front().frames = {std::to_string(i) + ".png"};
            REQUIRE(renderer.stream_model(mesh, read, 1.0f) == i);
            instances[static_cast<std::size_t>(i)].transform[3].x = 0.0f;
        }
        instances[2].transient = false;
        instances[4].placement_preview = render::ObjectRenderer::PlacementPreview::Blocked;
        instances[5].transient = true;
        step();
        REQUIRE(reads.size() == 4);
        CHECK(reads[0] == "4.png");
        CHECK(reads[1] == "5.png");
        step();
        CHECK(renderer.drawable(4));
        CHECK(renderer.drawable(5));
        CHECK_FALSE(renderer.drawable(0));
        renderer.clear_models();

        int reloads = 0;
        auto large = mesh;
        large.vertices.reserve(16u * 1024 * 1024 / sizeof(assets::Vertex) + 1);
        REQUIRE(renderer.stream_model(std::move(large), read, 1.0f, [&] {
            ++reloads;
            return mesh;
        }) == 0);
        active = {};
        step();
        CHECK(reloads == 0);
        CHECK(renderer.waiting_bytes() == 0);
        active = std::span(instances).first(1);
        step();
        CHECK(reloads == 1);
        step();
        CHECK(renderer.drawable(0));
        renderer.clear_models();

        // Hold the first reader on its own worker. The second model shares that reservation, the
        // third can appear immediately. Neither worker pool needs sleeps or a timeout to order the test.
        std::promise<void> release;
        const auto slow = [gate = release.get_future().share()](std::string_view) {
            gate.wait();
            return std::optional<std::vector<std::byte>>{};
        };
        core::set_workers(&stalled);
        REQUIRE(renderer.stream_model(mesh, slow, 1.0f) == 0);
        step(false);
        core::set_workers(&worker);
        REQUIRE(renderer.stream_model(mesh, read, 1.0f) == 1);
        mesh.materials.front().frames = {"independent.png"};
        REQUIRE(renderer.stream_model(mesh, read, 1.0f) == 2);
        active = std::span(instances).subspan(1, 2);
        step();
        step();
        CHECK_FALSE(renderer.drawable(0));
        CHECK_FALSE(renderer.drawable(1));
        CHECK(renderer.drawable(2));
        // A visible transient still needs model 0 even though it left the scene. Queue one
        // more regular upload while its read is stalled, then make both ready together.
        instances[1].transient = true;
        mesh.materials.front().frames = {"backlog.png"};
        REQUIRE(renderer.stream_model(mesh, read, 1.0f) == 3);
        active = std::span(instances).subspan(1, 3);
        step();
        release.set_value();
        std::promise<void> finished;
        auto done = finished.get_future();
        auto marker = stalled.run([&] { finished.set_value(); });
        done.wait();
        marker.wait();
        step();
        CHECK(renderer.drawable(0));
        CHECK(renderer.drawable(1));
        CHECK_FALSE(renderer.drawable(3));
        step();
        CHECK(renderer.drawable(3));
        instances[1].transient = false;
        renderer.clear_models();

        // Four obsolete reads still own their slots. Use a separate FIFO for the new arrival
        // so a marker can prove completion without releasing any of the previous work.
        std::promise<void> resume;
        const auto blocked = [gate = resume.get_future().share()](std::string_view) {
            gate.wait();
            return std::optional<std::vector<std::byte>>{};
        };
        for (int i = 0; i < 4; ++i) {
            mesh.materials.front().frames = {"stale" + std::to_string(i) + ".png"};
            REQUIRE(renderer.stream_model(mesh, blocked, 1.0f) == i);
        }
        core::set_workers(&stalled);
        active = std::span(instances).first(4);
        step(false);
        core::set_workers(&worker);
        mesh.materials.front().frames = {"urgent.png"};
        REQUIRE(renderer.stream_model(mesh, read, 1.0f) == 4);
        instances[4].placement_preview = render::ObjectRenderer::PlacementPreview::None;
        active = std::span(instances).subspan(4, 1);
        step();
        step();
        CHECK_FALSE(renderer.drawable(4));
        instances[4].transient = true;
        step();
        step();
        CHECK(renderer.drawable(4));
        CHECK(renderer.pending_count() == 4);
        resume.set_value();
        renderer.clear_models();
        CHECK(renderer.pending_count() == 0);
        CHECK(renderer.visible_pending() == 0);
        CHECK(renderer.model_count() == 0);
        CHECK_FALSE(renderer.any_in_reach(glm::vec3(0.0f), 2.0f));
    }
    SUBCASE("Changing zones reuses the pipelines and forgets the old casters and textures") {
        SUBCASE("Opaque materials with a single colour attachment") {
            REQUIRE_FALSE(vk.scene_motion());
        }
        SUBCASE("Cutouts with temporal rendering, both motion keys and all point shadow faces") {
            options.upscaler = render::Upscaler::Taa;
            options.quality = render::render_quality({3});
            options.modern_lighting = true;
            options.light_shadows = 8;
            options.light_shadow_size = 128;
            vk.set_scene_options(options, shaders);
            CHECK(vk.scene_motion() == vk.caps().independent_blend);
            REQUIRE(vk.point_shadow_slots() == 8);
        }
        GameDir game(data.path());
        core::WorkerPool workers(2);
        struct RestoreWorkers {
            core::WorkerPool* previous = core::workers();
            ~RestoreWorkers() { core::set_workers(previous); }
        } restore_workers;
        std::unique_ptr<app::WorldObjects> objects;
        {
            // Make a rebuild on either unload or load fail even if the driver has a warm pipeline cache.
            test::ScratchDir startup("object_shaders");
            for (const char* name : {"object.vert.spv", "object.frag.spv", "motion_object.vert.spv",
                                     "motion_object.frag.spv", "object_shadow.vert.spv",
                                     "object_shadow.frag.spv", "object_mirror.vert.spv", "dynamic_mirror.frag.spv",
                                     "object_point_shadow.vert.spv", "object_point_shadow.frag.spv"})
                std::filesystem::copy_file(shaders / name, startup.path() / name);
            objects = std::make_unique<app::WorldObjects>(vk, game, startup.path());
        }

        assets::Mesh mesh;
        mesh.vertices = {{{-0.5f, -0.5f, 0.5f}}, {{0.5f, -0.5f, 0.5f}}, {{0.0f, 0.5f, 0.5f}}};
        mesh.indices = {0, 1, 2};
        mesh.parts.push_back({0, 3, 0});
        mesh.materials.emplace_back().frames = {"door.png"};
        if (options.light_shadows) mesh.materials.front().blend = assets::BlendMode::Masked;
        render::SceneLighting lighting;
        lighting.shadow_view_proj[0] = glm::mat4(1.0f);
        assets::Zone zone;
        zone.terrain.push_back(mesh);
        zone.lights.push_back({{0, 0, 2}, {1, 1, 1}, 5});
        if (options.quality.reflections) {
            auto water = mesh;
            water.materials.front().eqg_shader = assets::EqgShader::Water;
            zone.terrain.push_back(std::move(water));
        }
        render::WorldDetail detail;
        render::AmbientProbe room;
        room.add(glm::vec3(0), 0x80804020u);
        detail.update(lighting, room, glm::vec3(0), options.quality, true, 0.1f);
        if (options.quality.world_fx) {
            detail.track(1, glm::vec3(-2, 0, 0), 4);
            detail.track(1, glm::vec3(0), 4);
            detail.impact(glm::vec3(0), 1);
            detail.write_marks(lighting);
            REQUIRE(lighting.detail.w == 2);
        }
        render::ZoneRenderer lamps(vk, zone, shaders);
        lamps.set_lighting(lighting);
        if (options.quality.reflections) REQUIRE(lamps.has_water());
        const auto empty_grid = vk.lamp_grid({});
        REQUIRE(empty_grid != VK_NULL_HANDLE);
        std::array<VkDescriptorSet, render::VkContext::kFramesInFlight> grids{};
        for (int pass = 0; pass < 3; ++pass) {
            core::set_workers(pass ? &workers : nullptr);
            zone.name = "test" + std::to_string(pass);
            objects->set_zone(&zone, nullptr);
            auto* renderer = objects->renderer();
            if (pass == 1) {
                lighting.params.x = 1.0f;
                lighting.vision.w = 1.0f;
                lighting.carried.z = render::kLampLightDistance;
                zone.lights.front().radius = 10;
                lamps.refresh_light_grid(zone);
            }
            renderer->set_lighting(lighting);
            int reads = 0;
            const auto read = [&](std::string_view name) -> std::optional<std::vector<std::byte>> {
                if (name == "error.png") throw std::runtime_error("archive read failed");
                if (name != "door.png") return std::nullopt;
                ++reads;
                const std::array pixel{std::byte{0xff}, static_cast<std::byte>(pass), std::byte{0}, std::byte{0xff}};
                const auto png = encode_png_rgba(pixel, 1, 1);
                const auto bytes = std::as_bytes(std::span(png));
                return std::vector<std::byte>(bytes.begin(), bytes.end());
            };
            if (pass == 1) {
                auto broken = mesh;
                broken.materials.front().frames.push_back("error.png");
                CHECK_THROWS_AS(renderer->add_model(std::move(broken), read), std::runtime_error);
                CHECK(renderer->model_count() == 0);
                CHECK(reads == 1);
                reads = 0;
            }
            if (pass == 2) {
                // A previous job fails while a new one makes room. Preserve the four published handles,
                // allow a retry of the texture, and abandon the pending work safely on a zone change.
                for (int i = 0; i < 4; ++i) REQUIRE(renderer->add_model(mesh, read) == i);
                {
                    FailObjectView failure;
                    CHECK_THROWS_AS(renderer->add_model(mesh, read), std::runtime_error);
                }
                REQUIRE(renderer->model_count() == 4);
                REQUIRE(renderer->add_model(mesh, read) == 4);
                CHECK(reads == 2);
                renderer->clear_models();
                reads = 0;
            }
            // Cross the queue limit, sharing a single source across jobs. The last model's input is gone
            // before prepare, but it must be ready to cast and draw on the very first frame.
            for (int i = 0; i < 6; ++i) {
                auto temporary = mesh;
                REQUIRE(renderer->add_model(std::move(temporary), read) == i);
            }
            CHECK(reads == 1);
            using Object = render::ObjectRenderer;
            std::array instances{Object::Instance{5}, Object::Instance{5}};
            instances[0].motion_key = Object::make_motion_key(5, 42);
            instances[1].motion_key = Object::make_motion_key(7, 42);
            CHECK(instances[0].motion_key != instances[1].motion_key);
            for (unsigned i = 0; i < render::VkContext::kFramesInFlight; ++i) {
                REQUIRE(window.poll_events());
                auto frame = vk.begin_frame_commands();
                REQUIRE(frame);
                CHECK(vk.lamp_grid(*frame) == empty_grid);
                if (pass < 2) {
                    lamps.share_light_grid(*frame);
                    auto& set = grids[frame->frame_slot];
                    if (pass == 0) set = vk.lamp_grid(*frame);
                    CHECK(set == vk.lamp_grid(*frame));
                    CHECK(set != empty_grid);
                    CHECK(set != VK_NULL_HANDLE);
                }
                if (pass == 1 && i == 0) {
                    FailObjectSubmit failure;
                    CHECK_THROWS_AS(renderer->prepare(*frame, instances), std::runtime_error);
                    CHECK_FALSE(renderer->any_in_reach(glm::vec3(0.0f), 5.0f));
                }
                renderer->prepare(*frame, instances);
                CHECK(renderer->any_in_reach(glm::vec3(0.0f), 5.0f));
                if (options.light_shadows) {
                    const auto last = render::point_shadow_cubes(vk.point_shadow_slots()) - 1;
                    for (std::uint32_t face = 0; face < render::kPointShadowFaces; ++face) {
                        vk.begin_point_shadow(*frame, last, face, true);
                        renderer->draw_point_shadow(*frame, glm::vec3(0.0f), 5.0f, face);
                        vk.end_point_shadow(*frame);
                    }
                }
                vk.begin_shadow_cascade(*frame, 0);
                renderer->draw_shadow(*frame, 0);
                vk.end_shadow_cascade(*frame);
                if (options.quality.reflections)
                    lamps.prepare_reflection(*frame, glm::mat4(1.0f), glm::vec3(0, 0, 1), {}, nullptr, renderer);
                vk.begin_scene(*frame, glm::vec4(0.0f));
                renderer->draw_prepared(*frame, glm::mat4(1.0f), glm::vec3(0.0f), {});
                REQUIRE(vk.end_frame(*frame).submitted);
            }
            auto abandoned = mesh;
            abandoned.materials.front().frames = {"other.png"};
            REQUIRE(renderer->add_model(std::move(abandoned), read) == 6);
            objects->set_zone(nullptr, nullptr); // joins outstanding work without drawing it
            CHECK(objects->renderer()->model_count() == 0);
            CHECK_FALSE(objects->renderer()->any_in_reach(glm::vec3(0.0f), 5.0f));
            REQUIRE_FALSE(vk.device_lost());
        }
    }
    SUBCASE("GPU visibility rejects occluded, out-of-view, disabled and out-of-band chunks") {
        options.msaa = 1;
        options.modern_lighting = true;
        vk.set_scene_options(options, shaders);
        if (!render::zone_visibility_supported(vk.caps(), vk.scene_samples(), 5)) return;
        std::array<render::VisibilityChunk, 1030> chunks{};
        for (auto& c : chunks) {
            c.lo = {-0.1f, -0.1f, 0.7f, 0};
            c.hi = {0.1f, 0.1f, 0.8f, 0};
            c.draw = {3, 2, 0, 1};
        }
        // Force multiple workgroups for one material. Keep just the first and last chunks visible.
        for (std::size_t i = 6; i + 1 < chunks.size(); ++i) chunks[i].origin.w = 1.0f;
        // Three ground blocks at levels 1, 2 and 0: the chunks' own 3 indices count only at level 0.
        chunks.front().coarse = {0, 6, 0, 9};
        chunks.front().more.x = 0;
        chunks.back().coarse = {0, 12, 0, 15};
        chunks.back().more.x = 1;
        chunks[5].coarse = {0, 18, 0, 21};
        chunks[5].more.x = 2;
        const std::array<std::uint8_t, 3> levels{1, 2, 0};
        chunks[1].lo.z = 0.1f;
        chunks[1].hi.z = 0.2f;
        chunks[2].lo.x = 2.0f;
        chunks[2].hi.x = 3.0f;
        chunks[3].origin.w = 1.0f;
        chunks[4].hi.w = 3.0f;
        chunks[4].origin.x = 4.0f;
        render::ZoneVisibility visibility(vk);
        const std::array ranges{glm::uvec2{0, 3}, glm::uvec2{3, 1027}};
        visibility.create(chunks, shaders, ranges, levels.size());
        render::VisibilityResult last{};
        std::uint64_t first_frame = 0;
        // The commands of the last frame, copied out to check both lists.
        const std::size_t command_count = 2 * std::size_t{visibility.list_size()};
        VkBufferCreateInfo copy_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        copy_info.size = command_count * sizeof(VkDrawIndexedIndirectCommand);
        copy_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo copy_alloc{};
        copy_alloc.usage = VMA_MEMORY_USAGE_AUTO;
        copy_alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VkBuffer copy = VK_NULL_HANDLE;
        VmaAllocation copy_memory{};
        VmaAllocationInfo copied{};
        REQUIRE(vmaCreateBuffer(vk.allocator(), &copy_info, &copy_alloc, &copy, &copy_memory, &copied) == VK_SUCCESS);
        // The pre-pass drew chunks 0 (shows) and 1 (hidden): of the three that show, 5 and the last are late.
        std::vector<std::uint32_t> early(visibility.bit_words(), 0);
        early[0] = 0b11u;
        REQUIRE(visibility.can_draw_late());
        for (unsigned i = 0; i <= render::VkContext::kFramesInFlight; ++i) {
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            vk.begin_scene(*frame, glm::vec4(0));
            VkClearAttachment attachment{};
            attachment.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            attachment.clearValue.depthStencil.depth = 0.6f;
            const VkClearRect rect{{{0, 0}, frame->extent}, 0, 1};
            vkCmdClearAttachments(frame->cmd, 1, &attachment, 1, &rect);
            REQUIRE(vk.after_zone_depth(*frame, [&](VkDescriptorImageInfo depth) {
                if (i == 0) first_frame = vk.frames_begun();
                last = visibility.dispatch(*frame, depth, glm::mat4(1), glm::vec3(0), 1.0f, 1, 100 + i,
                                           vk.frames_begun(), levels, early);
                VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
                barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
                barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
                barrier.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
                barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
                VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                dependency.memoryBarrierCount = 1;
                dependency.pMemoryBarriers = &barrier;
                vkCmdPipelineBarrier2(frame->cmd, &dependency);
                const VkBufferCopy region{0, 0, copy_info.size};
                vkCmdCopyBuffer(frame->cmd, visibility.command_buffer(frame->frame_slot), copy, 1, &region);
            }));
            REQUIRE(vk.end_frame(*frame).submitted);
        }
        REQUIRE(vk.wait_idle());
        REQUIRE(vmaInvalidateAllocation(vk.allocator(), copy_memory, 0, VK_WHOLE_SIZE) == VK_SUCCESS);
        const std::span commands(static_cast<const VkDrawIndexedIndirectCommand*>(copied.pMappedData), command_count);
        // Six groups (chunks 0 to 2, 3 to 258, 259 to 514, 515 to 770, 771 to 1026, 1027 to 1029): each list packs a
        // group at its first chunk and counts it in its header, after the 1,030 chunks. The late list: chunk 5, then
        // the last at level 2.
        const std::size_t late = visibility.list_size();
        CHECK(late == chunks.size() + 6);
        CHECK(commands[0].indexCount == 6);
        const std::array<unsigned, 6> late_heads{0, 1, 0, 0, 0, 1};
        for (std::size_t g = 0; g < late_heads.size(); ++g)
            CHECK(commands[late + chunks.size() + g].indexCount == late_heads[g]);
        CHECK(commands[late + 3].indexCount == 3);
        CHECK(commands[late + 1027].indexCount == 15);
        CHECK(commands[late + 1027].instanceCount == 2);
        vmaDestroyBuffer(vk.allocator(), copy, copy_memory);
        CHECK(last.counts.visible == 3);
        CHECK(last.counts.late == 2);
        // The bit per chunk that shows.
        std::vector<std::uint32_t> shown(visibility.bit_words(), 0);
        shown[0] = 1u | 1u << 5;
        shown[1029 / 32] |= 1u << (1029 % 32);
        CHECK(std::vector<std::uint32_t>(visibility.seen().begin(), visibility.seen().end()) == shown);
        CHECK(last.counts.hidden == 1);
        CHECK(last.counts.triangles == (6 / 3 + 15 / 3 + 3 / 3) * 2);
        // The counts come with what the slot's previous use was made with.
        CHECK(last.sent == 100);
        CHECK(last.frame == first_frame);
    }
    SUBCASE("Depth tiles: the shader keeps the farthest depth of each tile, read back when its frame slot returns") {
        options.msaa = 1;
        options.modern_lighting = true;
        vk.set_scene_options(options, shaders);
        render::DepthTilesPass pass(vk, shaders);
        render::DepthTiles tiles;
        const glm::mat4 view(3.0f);
        std::vector<float> expected;
        VkExtent2D extent{};
        std::uint64_t number = 0;
        auto result = render::DepthTilesPass::Result::Waiting;
        for (unsigned i = 0; i <= render::VkContext::kFramesInFlight; ++i) {
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            if (i) {
                result = pass.collect(*frame, number, tiles);
                CHECK((result == render::DepthTilesPass::Result::Taken) == (i == render::VkContext::kFramesInFlight));
                CHECK(pass.collect(*frame, number + 100, tiles) == render::DepthTilesPass::Result::Failed);
            }
            vk.begin_scene(*frame, glm::vec4(0));
            if (i == 0) {
                extent = frame->extent;
                number = vk.frames_begun();
                // Rectangles that start and end within tiles, one of a single pixel and one to the last pixel.
                struct Patch { std::int32_t x, y; std::uint32_t w, h; float depth; };
                const Patch patches[] = {{0, 0, extent.width, extent.height, 0.75f}, {3, 5, 30, 9, 0.5f},
                                         {41, 17, 1, 1, 0.25f}, {8, 24, 8, 8, 0.875f},
                                         {static_cast<std::int32_t>(extent.width) - 1,
                                          static_cast<std::int32_t>(extent.height) - 1, 1, 1, 0.125f}};
                std::vector<float> pixels(std::size_t{extent.width} * extent.height);
                for (const Patch& p : patches) {
                    VkClearAttachment attachment{};
                    attachment.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
                    attachment.clearValue.depthStencil.depth = p.depth;
                    const VkClearRect rect{{{p.x, p.y}, {p.w, p.h}}, 0, 1};
                    vkCmdClearAttachments(frame->cmd, 1, &attachment, 1, &rect);
                    for (std::uint32_t y = 0; y < p.h; ++y)
                        for (std::uint32_t x = 0; x < p.w; ++x)
                            pixels[(static_cast<std::size_t>(p.y) + y) * extent.width +
                                   static_cast<std::size_t>(p.x) + x] = p.depth;
                }
                const std::size_t across = render::DepthTiles::across(extent.width);
                expected.assign(render::DepthTiles::count(extent.width, extent.height), 1.0f);
                for (std::uint32_t y = 0; y < extent.height; ++y)
                    for (std::uint32_t x = 0; x < extent.width; ++x) {
                        float& t = expected[y / render::DepthTiles::kTile * across + x / render::DepthTiles::kTile];
                        t = std::min(t, pixels[std::size_t{y} * extent.width + x]);
                    }
                REQUIRE(vk.after_zone_depth(*frame, [&](VkDescriptorImageInfo depth) {
                    pass.record(*frame, depth, view);
                }));
            }
            REQUIRE(vk.end_frame(*frame).submitted);
        }
        REQUIRE(result == render::DepthTilesPass::Result::Taken);
        CHECK(tiles.view_proj() == view);
        CHECK(std::vector<float>(tiles.tiles().begin(), tiles.tiles().end()) == expected);
    }
    SUBCASE("Skipping hidden grass leaves out the squares behind the scene, and only those") {
        options.msaa = 1;
        options.modern_lighting = true;
        vk.set_scene_options(options, shaders);
        // A wall 20 units off over the left half of the picture, nothing over the right.
        const glm::vec3 left_far(50.0f, 20.0f, 0.0f), right_far(50.0f, -20.0f, 0.0f), left_near(10.0f, 4.0f, 0.0f);
        std::vector<render::FloraPlant> plants(1 + 3 + 70);
        for (auto& p : plants) {
            p.position_turn = glm::vec4(left_far, 0.0f);
            p.size = {3.2f, 2.0f, 0.0f, 0.0f};
        }
        plants[2].position_turn = glm::vec4(right_far, 0.0f);
        plants[3].position_turn = glm::vec4(left_near, 0.0f);
        std::array<render::rhi::FloraDraw, 3> draws{};
        draws[0].vertices = 12; // pictured plants: not tested
        draws[0].count = 1;
        for (std::uint32_t i = 1; i < 3; ++i) {
            draws[i].lawn = 1;
            draws[i].vertices = 735;
            draws[i].first = i == 1 ? 1 : 4;
            draws[i].count = i == 1 ? 3 : 70; // more than a workgroup
            draws[i].wide = 0.1f;
            draws[i].number = i + 4;
        }
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = plants.size() * sizeof(render::FloraPlant);
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        VmaAllocationCreateInfo alloc{};
        alloc.usage = VMA_MEMORY_USAGE_AUTO;
        alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation memory{};
        VmaAllocationInfo mapped{};
        REQUIRE(vmaCreateBuffer(vk.allocator(), &info, &alloc, &buffer, &memory, &mapped) == VK_SUCCESS);
        std::memcpy(mapped.pMappedData, plants.data(), static_cast<std::size_t>(info.size));
        REQUIRE(vmaFlushAllocation(vk.allocator(), memory, 0, VK_WHOLE_SIZE) == VK_SUCCESS);
        {
            render::LawnCullPass pass(vk, shaders);
            render::rhi::FloraCounts counts;
            for (unsigned i = 0; i <= render::VkContext::kFramesInFlight; ++i) {
                REQUIRE(window.poll_events());
                auto frame = vk.begin_frame_commands();
                REQUIRE(frame);
                counts = pass.collect(*frame);
                CHECK((counts.count != 0) == (i == render::VkContext::kFramesInFlight));
                const float aspect =
                    static_cast<float>(frame->extent.width) / static_cast<float>(frame->extent.height);
                glm::mat4 turn(1.0f); // reverse Z
                turn[2][2] = -1.0f;
                turn[3][2] = 1.0f;
                const glm::mat4 view =
                    turn * glm::perspectiveRH_ZO(1.5f, aspect, 1.0f, 1000.0f) *
                    glm::lookAtRH(glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
                const glm::vec4 wall = view * glm::vec4(20.0f, 0.0f, 0.0f, 1.0f);
                vk.begin_scene(*frame, glm::vec4(0));
                VkClearAttachment clear{};
                clear.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
                clear.clearValue.depthStencil.depth = wall.z / wall.w;
                const VkClearRect rect{{{0, 0}, {frame->extent.width / 2, frame->extent.height}}, 0, 1};
                vkCmdClearAttachments(frame->cmd, 1, &clear, 1, &rect);
                REQUIRE(vk.after_zone_depth(*frame, [&](VkDescriptorImageInfo depth) {
                    CHECK_FALSE(pass.record(*frame, depth, glm::mat4(1.0f), buffer,
                                            static_cast<std::uint32_t>(plants.size()), draws)); // no perspective
                    CHECK(pass.record(*frame, depth, view, buffer, static_cast<std::uint32_t>(plants.size()), draws));
                }));
                REQUIRE(vk.end_frame(*frame).submitted);
            }
            REQUIRE(counts.count == 3);
            CHECK(counts.draws[0].asked == 0);
            CHECK(counts.draws[1].number == 5);
            CHECK(counts.draws[1].asked == 3);
            CHECK(counts.draws[1].kept == 2);
            CHECK(counts.draws[2].asked == 70);
            CHECK(counts.draws[2].kept == 0);
        }
        REQUIRE(vk.wait_idle());
        vmaDestroyBuffer(vk.allocator(), buffer, memory);
    }
    SUBCASE("Two-round culling misses nothing: first frames, a camera jump, a frame without its test") {
        options.msaa = 1;
        options.modern_lighting = true;
        options.depth_prepass = true;
        options.dither = false;
        assets::Zone zone;
        const auto panel = [&](const char* actor, const char* file, float half, float depth) {
            auto& mesh = zone.objects[actor];
            mesh.vertices = {{{-half, -half, 0}}, {{half, -half, 0}}, {{half, half, 0}}, {{-half, half, 0}}};
            mesh.indices = {0, 1, 2, 0, 2, 3};
            mesh.parts.push_back({0, 6, 0});
            auto& mat = mesh.materials.emplace_back();
            mat.frames = {file};
            mat.two_sided = true;
            std::array<std::byte, 4> pixel{std::byte{255}, std::byte{0}, std::byte{0}, std::byte{255}};
            const auto png = encode_png_rgba(pixel, 1, 1);
            const auto bytes = std::as_bytes(std::span(png));
            zone.generated_files[file].assign(bytes.begin(), bytes.end());
            auto& p = zone.placements.emplace_back();
            p.actor = actor;
            p.transform[3].z = depth;
        };
        // Reverse Z: the wide panel at 0.75 hides the small one at 0.5.
        panel("wall", "wall.png", 0.6f, 0.75f);
        panel("behind", "behind.png", 0.2f, 0.5f);
        const glm::mat4 front(1.0f);
        // The jump: x moves with the depth, so the wall leaves the view and the small panel stands in the middle.
        glm::mat4 aside(1.0f);
        aside[2][0] = 8.0f;
        aside[3][0] = -4.0f;
        game::ViewDistance view;
        view.fog_start = 100.0f;
        view.fog_end = 500.0f;
        const glm::vec3 eye(0, 0, 2);
        const auto lighting = [] {
            auto l = render::classic_full_bright();
            l.params.x = 1.0f; // the modern lighting, which has the pre-pass
            return l;
        }();
        std::vector<std::byte> pixels;
        std::size_t centre = 0; // of the last frame read
        bool left_out = false;
        const auto draw = [&](render::ZoneRenderer& renderer, const glm::mat4& vp, bool test) {
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            // Green where nothing is drawn: a block missing from the depth fails the colour pass's equal test.
            vk.begin_scene(*frame, glm::vec4(0, 1, 0, 1));
            renderer.draw_depth(*frame, vp, eye, view, 0);
            if (test && renderer.gpu_visibility()) renderer.cull_opaque(*frame);
            left_out = renderer.depth_late_pending();
            renderer.draw_depth_late(*frame, vp, eye, view, 0);
            renderer.draw(*frame, vp, eye, view, 0);
            REQUIRE(vk.request_frame([&](std::vector<std::byte> read, std::uint32_t w, std::uint32_t h) {
                centre = (std::size_t{h / 2} * w + w / 2) * 4;
                pixels = std::move(read);
            }));
            REQUIRE(vk.end_frame(*frame).submitted);
            return pixels;
        };
        const auto reference = [&](const glm::mat4& vp) {
            options.quality.culling = render::CullMode::Cpu;
            vk.set_scene_options(options, shaders);
            render::ZoneRenderer renderer(vk, zone, shaders);
            renderer.set_lighting(lighting);
            return draw(renderer, vp, true);
        };
        const auto front_reference = reference(front), aside_reference = reference(aside);
        REQUIRE(front_reference != aside_reference);
        // The small panel shows after the jump: the centre pixel is not the clear's green.
        REQUIRE(aside_reference.size() > centre + 2);
        REQUIRE(std::to_integer<unsigned>(aside_reference[centre + 1]) < 128u);
        options.quality.culling = render::CullMode::Gpu;
        vk.set_scene_options(options, shaders);
        render::ZoneRenderer renderer(vk, zone, shaders);
        renderer.set_lighting(lighting);
        constexpr unsigned kFrames = 2 * render::VkContext::kFramesInFlight + 2;
        for (unsigned i = 0; i < kFrames; ++i) CHECK(draw(renderer, front, true) == front_reference);
        if (!renderer.gpu_visibility()) return; // no indirect draws on this card
        const bool two_rounds = left_out;
        CHECK(two_rounds);
        for (unsigned i = 0; i < kFrames; ++i) CHECK(draw(renderer, aside, true) == aside_reference);
        // Long enough that the small panel is no longer held as early.
        constexpr auto kForgotten = render::kEarlyHold + render::VkContext::kFramesInFlight + 2;
        for (unsigned i = 0; i < kForgotten; ++i) CHECK(draw(renderer, front, true) == front_reference);
        // A wrong list and no test this frame: the blocks left out are drawn all the same.
        CHECK(draw(renderer, aside, false) == aside_reference);
        CHECK(left_out);
    }
    SUBCASE("Zone glass follows the camera across materials and repeated placements") {
        options.dither = false;
        vk.set_scene_options(options, shaders);
        const auto capture = [&](bool rename, bool reverse, bool sandwich, bool instanced) {
            assets::Zone zone;
            auto panel = [&](const char* actor, const char* file, std::size_t channel, float depth) {
                auto& mesh = zone.objects[actor];
                mesh.vertices = {{{-0.5f, -0.5f, 0}}, {{0.5f, -0.5f, 0}}, {{0.5f, 0.5f, 0}}, {{-0.5f, 0.5f, 0}}};
                mesh.indices = {0, 1, 2, 0, 2, 3};
                mesh.parts.push_back({0, 6, 0});
                auto& mat = mesh.materials.emplace_back();
                mat.frames = {file};
                mat.two_sided = true;
                mat.blend = assets::BlendMode::Transparent50;
                if (instanced) zone.draw_objects[actor] = mesh;
                std::array<std::byte, 4> pixel{};
                pixel[channel] = pixel[3] = std::byte{255};
                const auto png = encode_png_rgba(pixel, 1, 1);
                const auto bytes = std::as_bytes(std::span(png));
                zone.generated_files[file].assign(bytes.begin(), bytes.end());
                auto& p = zone.placements.emplace_back();
                p.actor = actor;
                p.transform[3].z = depth;
            };
            panel("red", rename ? "b.png" : "a.png", 0, 0.75f);
            panel("blue", rename ? "a.png" : "b.png", 2, 0.5f);
            if (sandwich) {
                zone.placements.push_back(zone.placements.front());
                zone.placements.back().transform[3].z = 0.25f;
            }
            render::ZoneRenderer renderer(vk, zone, shaders);
            renderer.set_lighting(render::classic_full_bright());
            glm::mat4 vp(1.0f);
            if (reverse) {
                vp[2][2] = -1;
                vp[3][2] = 1;
            }
            game::ViewDistance view;
            view.fog_start = 100.0f;
            view.fog_end = 500.0f;
            const glm::vec3 eye(0, 0, reverse ? -1 : 2);
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            vk.begin_scene(*frame, glm::vec4(0, 0, 0, 1));
            renderer.draw(*frame, vp, eye, view, 0, render::ZonePhase::Opaque);
            vk.begin_translucent(*frame, false);
            renderer.draw(*frame, vp, eye, view, 0, render::ZonePhase::Translucent);
            std::array<unsigned, 2> rb{};
            REQUIRE(vk.request_frame([&](std::vector<std::byte> pixels, std::uint32_t w, std::uint32_t h) {
                const auto centre = (std::size_t{h / 2} * w + w / 2) * 4;
                REQUIRE(pixels.size() > centre + 2);
                rb = {std::to_integer<unsigned>(pixels[centre]), std::to_integer<unsigned>(pixels[centre + 2])};
            }));
            REQUIRE(vk.end_frame(*frame).submitted);
            return rb;
        };
        const auto front = capture(false, false, false, false);
        CHECK(front[0] > front[1]);
        CHECK(front[1] > 0);
        CHECK(capture(true, false, false, false) == front);
        const auto back = capture(false, true, false, false);
        CHECK(back[1] > back[0]);
        // Blue between two red panes contributes equally in both directions, even in one material batch.
        const auto middle = capture(false, false, true, false);
        CHECK(middle[1] == front[1]);
        CHECK(middle[0] > front[0]);
        CHECK(capture(true, true, true, false) == middle);
        CHECK(capture(false, false, true, true) == middle);
    }
    SUBCASE("World objects blend back to front and reserve matrix space for visible instances") {
        using Object = render::ObjectRenderer;
        options.dither = false; // Compare the same pixel across frames without the changing output noise.
        vk.set_scene_options(options, shaders);
        Object renderer(vk, shaders);
        renderer.set_lighting(render::classic_full_bright());
        auto panel = [&](const char* name, std::size_t channel, assets::BlendMode mode) {
            assets::Mesh mesh;
            mesh.vertices = {{{-0.5f, -0.5f, 0}}, {{0.5f, -0.5f, 0}}, {{0.5f, 0.5f, 0}}, {{-0.5f, 0.5f, 0}}};
            mesh.indices = {0, 1, 2, 0, 2, 3};
            mesh.parts.push_back({0, 6, 0});
            auto& material = mesh.materials.emplace_back();
            material.frames = {name};
            material.two_sided = true;
            material.blend = mode;
            return renderer.add_model(std::move(mesh), [channel](std::string_view) {
                std::array<std::byte, 4> pixel{};
                pixel[channel] = pixel[3] = std::byte{255};
                const auto png = encode_png_rgba(pixel, 1, 1);
                const auto bytes = std::as_bytes(std::span(png));
                return std::vector<std::byte>(bytes.begin(), bytes.end());
            });
        };
        Object::Instance red{panel("red.png", 0, assets::BlendMode::Transparent50)};
        Object::Instance blue{panel("blue.png", 2, assets::BlendMode::Transparent50)};
        Object::Instance solid{panel("green.png", 1, assets::BlendMode::Opaque)};
        red.motion_key = Object::make_motion_key(2, 1);
        blue.motion_key = Object::make_motion_key(2, 2);
        red.transform[3].z = 0.75f;
        blue.transform[3].z = 0.25f;
        const glm::mat4 vp(1.0f);
        const auto capture = [&](std::array<Object::Instance, 2> instances, const glm::mat4& projection) {
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            renderer.prepare(*frame, instances, &projection);
            vk.begin_scene(*frame, glm::vec4(0, 0, 0, 1));
            const glm::vec3 eye(0, 0, 2);
            game::ViewDistance view;
            view.fog_start = 100.0f;
            view.fog_end = 500.0f;
            renderer.draw_prepared(*frame, projection, eye, view, render::ObjectPhase::Opaque);
            vk.begin_translucent(*frame, false);
            renderer.draw_prepared(*frame, projection, eye, view, render::ObjectPhase::Translucent);
            std::array<unsigned, 2> rb{};
            REQUIRE(vk.request_frame([&](std::vector<std::byte> pixels, std::uint32_t w, std::uint32_t h) {
                const auto centre = (std::size_t{h / 2} * w + w / 2) * 4;
                REQUIRE(pixels.size() > centre + 2);
                rb = {std::to_integer<unsigned>(pixels[centre]), std::to_integer<unsigned>(pixels[centre + 2])};
            }));
            REQUIRE(vk.end_frame(*frame).submitted);
            return rb;
        };
        const auto front = capture({red, blue}, vp);
        CHECK(front[0] > front[1]);
        CHECK(front[1] > 0);
        CHECK(capture({blue, red}, vp) == front);
        auto opposite = vp;
        opposite[2][2] = -1;
        opposite[3][2] = 1;
        const auto back = capture({red, blue}, opposite);
        CHECK(back[1] > back[0]);
        red.transform[3].z = blue.transform[3].z;
        const auto tied = capture({red, blue}, vp);
        CHECK(capture({blue, red}, vp) == tied);

        const auto prepare = [&](const std::vector<Object::Instance>& instances) {
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            renderer.prepare(*frame, instances, &vp);
            vk.begin_scene(*frame, glm::vec4(0.0f));
            REQUIRE(vk.end_frame(*frame).submitted);
        };
        std::vector<Object::Instance> many(8192, blue);
        for (auto& item : many) item.transform[3].x = 500.0f;
        many.push_back({}); // Unavailable handles take no slot.
        many.push_back(solid);
        many.back().transform[3].x = 100.0f;
        many.push_back(solid);
        prepare(many);
        CHECK(renderer.stats().prepared == 8192);
        CHECK(renderer.stats().dropped == 2);
        CHECK(renderer.dropped(8190));
        CHECK(renderer.dropped(8191));
        CHECK_FALSE(renderer.dropped(8192)); // unloaded
        CHECK_FALSE(renderer.dropped(8193)); // off-camera caster
        CHECK_FALSE(renderer.dropped(8194));
        CHECK(renderer.stats().dropped_visible == 0);
        CHECK(renderer.any_in_reach(glm::vec3(0), 1.0f));
        CHECK(renderer.any_in_reach({100, 0, 0}, 1.0f)); // off-camera caster ahead of glass

        many.assign(8192, blue);
        solid.transient = true;
        many.push_back(solid);
        prepare(many);
        CHECK(renderer.stats().dropped_visible == 1);
        CHECK(renderer.dropped(8191));
        CHECK_FALSE(renderer.dropped(8192));
        CHECK(renderer.any_in_reach(glm::vec3(0), 1.0f));
        many[8191].model = solid.model;
        many.back() = red;
        many.back().placement_preview = Object::PlacementPreview::Allowed;
        prepare(many);
        CHECK_FALSE(renderer.any_in_reach(glm::vec3(0), 1.0f)); // preview displaced the last ordinary object
        prepare({});
        CHECK(renderer.stats().prepared == 0);
        CHECK(renderer.stats().dropped == 0);
        CHECK_FALSE(renderer.dropped(8191));
        REQUIRE(vk.wait_idle());
    }
    SUBCASE("An instance over the matrix limit loses its click target and emitter until it returns") {
        const auto* dir = std::getenv("EQ_GAME_DIR");
        if (!dir || !*dir) return;
        GameDir game(dir);
        if (!game.find("tradeskill_objects.eqg") || !game.find("Resources/OnDemandResources.txt")) return;
        assets::Zone zone;
        zone.name = "kurn";
        app::WorldObjects world(vk, game, shaders);
        world.set_zone(&zone, nullptr);
        auto offline = std::make_unique<net::GameConnection>(game);
        auto& drops = const_cast<std::vector<game::GroundObject>&>(offline->ground_objects());
        for (std::uint32_t i = 1; i <= 8193; ++i) {
            auto& drop = drops.emplace_back();
            drop.type = 1;
            drop.name = "IT10804";
            drop.drop_id = i;
        }
        const auto prepare = [&] {
            world.update(*offline, nullptr);
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            world.prepare(*frame);
            vk.begin_scene(*frame, glm::vec4(0.0f));
            REQUIRE(vk.end_frame(*frame).submitted);
        };
        const auto picks = [&](bool mouse) {
            std::vector<game::PickActor> actors;
            std::vector<app::WorldObjects::PickRef> refs;
            world.pick_actors(actors, refs, mouse);
            return refs.size();
        };
        prepare();
        REQUIRE(world.renderer()->stats().dropped == 1);
        CHECK(picks(true) == 8192);
        CHECK(picks(false) == 8193);
        CHECK(world.object_actors().size() == 8192);
        drops.pop_back();
        prepare();
        CHECK(world.renderer()->stats().dropped == 0);
        CHECK(picks(true) == 8192);
        CHECK(world.object_actors().size() == 8192);
        REQUIRE(vk.wait_idle());
    }
    SUBCASE("Distant ranges change the horizon and disappear again in thick fog") {
        options.quality.atmosphere = true;
        options.dither = false;
        vk.set_scene_options(options, shaders);
        assets::Sky sky;
        sky.index = 1;
        auto& mesh = sky.dome.emplace().mesh;
        mesh.vertices = {{{-0.5f, -0.5f, 0.5f}}, {{0.5f, -0.5f, 0.5f}}, {{0.0f, 0.5f, 0.5f}}};
        mesh.indices = {0, 1, 2};
        mesh.parts.push_back({0, 3, 0});
        mesh.materials.emplace_back();
        render::SkyRenderer renderer(vk, sky, shaders);
        render::HorizonSkyline rings;
        rings.radius = 15000.0f;
        rings.samples.fill(glm::vec4(0.16f, 0.24f, 0.0f, 0.0f));
        render::FlyCamera camera;
        camera.pitch = 0.12f;
        render::SkyFrame state;
        state.atmosphere = true;
        state.horizon_haze = glm::vec4(0.05f, 0.07f, 0.1f, 1.0f);
        state.haze_length = 2000.0f;
        auto capture = [&] {
            REQUIRE(window.poll_events());
            const auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            vk.begin_scene(*frame, glm::vec4(0.0f));
            renderer.draw(*frame, camera.projection(320, 240, 1000.0f), camera.view(), state);
            vk.begin_translucent(*frame, false);
            unsigned red = 0;
            REQUIRE(vk.request_frame([&](std::vector<std::byte> pixels, std::uint32_t w, std::uint32_t h) {
                red = std::to_integer<unsigned>(pixels.at((std::size_t{h / 2} * w + w / 2) * 4));
            }));
            REQUIRE(vk.end_frame(*frame).submitted);
            return red;
        };
        const auto clear = capture();
        state.skyline = &rings;
        CHECK(capture() < clear);
        state.haze_length = 300.0f;
        CHECK(capture() == clear);
        // Full overcast hides both ridges but leaves a dark rain cell along the initial bearing.
        state.haze_length = 2000.0f;
        state.storm = 1.0f;
        camera.pitch = 0.27f;
        const auto rain = capture();
        state.skyline = nullptr;
        CHECK(rain < capture());
        REQUIRE(vk.wait_idle());
    }
    SUBCASE("Skies reuse cloud noise and compatible pipelines, recovering from partial construction") {
        options.quality.atmosphere = true;
        vk.set_scene_options(options, shaders);
        assets::Sky sky;
        sky.index = 1;
        auto& mesh = sky.dome.emplace().mesh;
        mesh.vertices = {{{-0.5f, -0.5f, 0.5f}}, {{0.5f, -0.5f, 0.5f}}, {{0.0f, 0.5f, 0.5f}}};
        mesh.indices = {0, 1, 2};
        mesh.parts.push_back({0, 3, 0});
        mesh.materials.emplace_back();

        render::SkyRenderer::Cache cache;
        render::TargetRingRenderer markers(vk, shaders);
        render::TargetRingBatch batch;
        for (std::size_t i = 0; i < batch.kCapacity; ++i) {
            render::TargetRing ring;
            ring.radius = 1.0f + static_cast<float>(i);
            batch.add(ring);
        }
        const auto draw = [&](const std::filesystem::path& path, bool expect_clouds) {
            render::SkyRenderer renderer(vk, sky, path, nullptr, {}, &cache);
            render::SkyFrame state;
            state.atmosphere = state.volumetric_clouds = true;
            const glm::mat4 identity(1.0f);
            for (unsigned i = 0; i < render::VkContext::kFramesInFlight; ++i) {
                REQUIRE(window.poll_events());
                const auto frame = vk.begin_frame_commands();
                REQUIRE(frame);
                renderer.prepare(*frame, identity, identity, state);
                CHECK(renderer.volumetric_ready() == expect_clouds);
                CHECK((renderer.cloud_shade().imageView != VK_NULL_HANDLE) == expect_clouds);
                vk.begin_scene(*frame, glm::vec4(0.0f));
                renderer.draw(*frame, identity, identity, state);
                REQUIRE(vk.begin_depth_projectors(*frame));
                markers.draw(*frame, {}, batch);
                vk.begin_translucent(*frame, false);
                REQUIRE(vk.end_frame(*frame).submitted);
                CHECK_FALSE(vk.device_lost());
            }
        };
        std::filesystem::path directory;
        {
            test::ScratchDir temporary("sky_shaders");
            directory = temporary.path();
            for (const char* name : {"sky.vert.spv", "sky.frag.spv", "atmosphere.vert.spv", "clouds.comp.spv",
                                     "cloud_mask.comp.spv", "sky_lut.comp.spv"})
                std::filesystem::copy_file(shaders / name, directory / name);
            // The last stage fails. No half-initialised cache should reach the next attempt.
            CHECK_THROWS_AS(render::SkyRenderer(vk, sky, directory, nullptr, {}, &cache), std::runtime_error);
            CHECK_FALSE(cache);
            std::filesystem::copy_file(shaders / "atmosphere.frag.spv", directory / "atmosphere.frag.spv");
            draw(directory, false); // noise shader missing, fall back to the painted sky
            std::filesystem::copy_file(shaders / "cloud_noise.comp.spv", directory / "cloud_noise.comp.spv");
            draw(directory, true);
        }
        // Neither the sky pipelines nor the cloud generator can be rebuilt from the removed shader directory.
        sky.index = 2;
        draw(directory, true);
    }
    SUBCASE("Housing props follow spawn ownership and only scenery changes the visual floor") {
        GameDir game_dir(data.path());
        auto offline = std::make_unique<net::GameConnection>(game_dir);
        assets::Zone zone;
        zone.name = "housing";
        auto& mesh = zone.objects["TABLE_ACTORDEF"];
        mesh.vertices = {{{-2, -2, 0}}, {{0, 2, 0}}, {{2, -2, 0}}};
        mesh.indices = {0, 1, 2};
        mesh.parts.push_back({0, 3, 0});
        mesh.materials.emplace_back().frames = {"table.png"};
        app::WorldObjects world(vk, game_dir, shaders);
        world.set_zone(&zone, nullptr);
        auto& estate = const_cast<game::RealEstateManager&>(offline->real_estate());
        net::RePlacedItem item;
        item.re = 1;
        item.item_id = 2;
        item.tag = "TABLE";
        const auto update = [&] { world.update(*offline, nullptr); };
        const glm::vec3 above{0, 0, 2};
        const auto check_owner = [&](bool npc) {
            const auto visual = world.visual_generation(), floor = world.floor_generation();
            item.npc_item = npc; // same key, tag and pose
            estate.add_placed(item);
            update();
            CHECK(world.placed_bounds(1, 2).has_value() == !npc);
            CHECK(world.take_flora_changes().size() == 1);
            CHECK(world.visual_surface_below(above).has_value() == !npc);
            CHECK(world.floor_below(above, 0).has_value() == !npc);
            std::vector<game::PickActor> actors;
            std::vector<app::WorldObjects::PickRef> refs;
            world.pick_actors(actors, refs, false);
            CHECK(refs.empty() == npc);
            CHECK(world.visual_generation() != visual);
            CHECK(world.floor_generation() != floor);
        };
        check_owner(false);
        check_owner(true);
        check_owner(false);
        world.set_zone(&zone, nullptr);
        item.npc_item = true;
        estate.add_placed(item);
        const auto empty_visual = world.visual_generation();
        update();
        CHECK_FALSE(world.placed_bounds(1, 2));
        CHECK(world.take_flora_changes().empty());
        CHECK(world.visual_generation() == empty_visual);
        check_owner(false);

        // A preview moves, but the placed surface at the server's position hasn't changed.
        const auto visual = world.visual_generation(), floor = world.floor_generation();
        auto& placement = const_cast<game::Placement&>(offline->placement());
        net::RePlaceReply session;
        session.item = item;
        placement.begin(session);
        auto& drops = const_cast<std::vector<game::GroundObject>&>(offline->ground_objects());
        auto& coins = const_cast<std::unordered_map<std::uint32_t, game::GroundObject>&>(offline->loose_coins());
        drops.emplace_back().name = item.tag;
        coins[1].name = item.tag;
        for (float x : {4.0f, 8.0f}) {
            placement.move_to({x, 0, 0});
            drops[0].position.x = coins[1].position.x = x;
            update();
            REQUIRE(world.ghost_bounds());
            CHECK(world.ghost_bounds()->center.x == x);
            CHECK(world.visual_surface_below(above));
            CHECK_FALSE(world.visual_surface_below({x, 0, 2}));
            CHECK(world.visual_generation() == visual);
            CHECK(world.floor_generation() == floor);
        }
        drops.clear();
        coins.clear();
        placement.stop();
        update();
        CHECK(world.visual_generation() == visual);
        CHECK(world.floor_generation() == floor);

        // Passable scenery still contributes. Its movement invalidates effects but leaves collision alone.
        item.no_collision = true;
        estate.add_placed(item);
        update();
        CHECK(world.visual_generation() == visual);
        CHECK(world.floor_generation() != floor);
        const auto passable_floor = world.floor_generation();
        item.server_pos.x = 8;
        estate.add_placed(item);
        update();
        CHECK(world.visual_generation() != visual);
        CHECK(world.floor_generation() == passable_floor);
        CHECK_FALSE(world.visual_surface_below(above));
        CHECK(world.visual_surface_below({8, 0, 2}));

        auto& scenery = const_cast<std::vector<game::NamedSceneObject>&>(offline->named_scene_objects());
        const auto before_scenery = world.visual_generation();
        scenery.emplace_back().actor.name = item.tag;
        update();
        CHECK(world.visual_surface_below(above));
        CHECK(world.visual_generation() != before_scenery);
        const auto with_scenery = world.visual_generation();
        scenery.clear();
        update();
        CHECK_FALSE(world.visual_surface_below(above));
        CHECK(world.visual_generation() != with_scenery);
    }
    SUBCASE("Simulating device loss skips the driver fault query") {
        vk.simulate_device_lost();
        CHECK_FALSE(vk.begin_frame_commands());
        CHECK(vk.device_lost());
        CHECK(vk.device_lost_reason() == "simulated by /debug_gpulost");
    }
}
