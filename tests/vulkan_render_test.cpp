#include <doctest/doctest.h>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <utility>

#include <imgui.h>

#include "app/world_objects.h"
#include "assets/sky.h"
#include "assets/zone.h"
#include "core/game_dir.h"
#include "core/file_writer.h"
#include "core/png_write.h"
#include "core/worker_pool.h"
#include "game/view_distance.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "render/sky_renderer.h"
#include "render/target_ring_renderer.h"
#include "scratch_dir.h"
#include "ui/imgui_layer.h"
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
    SUBCASE("Changing zones reuses the pipelines and forgets the old casters and textures") {
        SUBCASE("Opaque materials with a single colour attachment") {
            REQUIRE_FALSE(vk.scene_motion());
        }
        SUBCASE("Cutouts with temporal rendering, both motion keys and all point shadow faces") {
            options.upscaler = render::Upscaler::Taa;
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
                                     "object_shadow.frag.spv", "object_point_shadow.vert.spv", "object_point_shadow.frag.spv"})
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
        for (int pass = 0; pass < 3; ++pass) {
            core::set_workers(pass ? &workers : nullptr);
            zone.name = "test" + std::to_string(pass);
            objects->set_zone(&zone, nullptr);
            auto* renderer = objects->renderer();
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
                const auto frame = vk.begin_frame_commands();
                REQUIRE(frame);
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
    SUBCASE("Skies reuse cloud noise and compatible pipelines, recovering from partial construction") {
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
                vk.begin_scene(*frame, glm::vec4(0.0f));
                renderer.draw(*frame, identity, identity, state);
                vk.begin_translucent(*frame, false);
                markers.draw(*frame, {}, batch);
                REQUIRE(vk.end_frame(*frame).submitted);
                CHECK_FALSE(vk.device_lost());
            }
        };
        std::filesystem::path directory;
        {
            test::ScratchDir temporary("sky_shaders");
            directory = temporary.path();
            for (const char* name : {"sky.vert.spv", "sky.frag.spv", "atmosphere.vert.spv", "clouds.comp.spv"})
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
    SUBCASE("Simulating device loss skips the driver fault query") {
        vk.simulate_device_lost();
        CHECK_FALSE(vk.begin_frame_commands());
        CHECK(vk.device_lost());
        CHECK(vk.device_lost_reason() == "simulated by /debug_gpulost");
    }
}
