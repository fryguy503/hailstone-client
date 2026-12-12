// Hidden-window integration with synthetic surface errors. No game files or broker required.
#include <doctest/doctest.h>

#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <utility>

#include "app/window_icon.h"
#include "core/file_writer.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "render/camera.h"
#include "render/vk_context.h"
#include "scratch_dir.h"

namespace {

struct LoseSurface {
    static inline PFN_vkQueuePresentKHR present;
    static inline PFN_vkAcquireNextImageKHR acquire;

    static VKAPI_ATTR VkResult VKAPI_CALL on_acquire(VkDevice, VkSwapchainKHR, std::uint64_t, VkSemaphore,
                                                     VkFence, std::uint32_t*) {
        return VK_ERROR_SURFACE_LOST_KHR;
    }
    static VKAPI_ATTR VkResult VKAPI_CALL on_present(VkQueue queue, const VkPresentInfoKHR* info) {
        // The real presentation consumes its semaphore. Simulate a surface loss reported on return.
        const VkResult r = present(queue, info);
        return r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR ? VK_ERROR_SURFACE_LOST_KHR : r;
    }
    explicit LoseSurface(bool at_acquire) {
        acquire = vkAcquireNextImageKHR;
        present = vkQueuePresentKHR;
        if (at_acquire) vkAcquireNextImageKHR = &on_acquire;
        else vkQueuePresentKHR = &on_present;
    }
    ~LoseSurface() {
        vkAcquireNextImageKHR = acquire;
        vkQueuePresentKHR = present;
    }
};

} // namespace

using namespace hailstone;

TEST_CASE("Vulkan renderer: an external upscaler that writes nothing falls back on the failed frame"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir dir("provider-failure");
    struct ResetPaths {
        ~ResetPaths() {
            core::file_writer().flush();
            platform::set_data_dir_for_tests({});
        }
    } reset;
    platform::set_data_dir_for_tests(dir.path());
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 320;
    desc.height = 240;
    platform::Window window(desc);
    // The example's failing build returns before recording any commands on its 30th evaluation.
    auto provider = render::load_upscaler_setting("failing", HAILSTONE_TEST_UPSCALERS_DIR, dir.path() / "copies");
    REQUIRE(provider);
    render::VkContext vk(window, true, std::move(provider));
    REQUIRE(vk.upscaler_provider());
    render::SceneOptions options;
    options.light_shadows = 0;
    options.shadow_size = 512;
    options.upscaler = render::Upscaler::External;
    options.dither = options.ambient_occlusion = options.distance_blur = false;
    options.bloom = 0.0f;
    SUBCASE("Native resolution uses the scene directly") {
        options.render_scale = 1.0f;
    }
    SUBCASE("A smaller scene is scaled to the whole view and breaks interpolation history") {
        options.render_scale = 0.75f;
        options.frame_gen = true;
    }
    vk.set_scene_options(options, shaders);
    REQUIRE(vk.can_screenshot());
    const render::FlyCamera camera;
    const auto before = dir.path() / "before.png";
    const auto failed = dir.path() / "failed.png";
    const auto recovered = dir.path() / "recovered.png";
    for (int number = 1; number <= 32; ++number) {
        CAPTURE(number);
        REQUIRE(window.poll_events());
        auto frame = vk.begin_frame_commands();
        REQUIRE(frame);
        REQUIRE(vk.temporal());
        REQUIRE(vk.frame_gen_active() == options.frame_gen);
        if (number <= 30) {
            REQUIRE(vk.active_upscaler_provider());
        } else {
            CHECK_FALSE(vk.upscaler_provider());
            CHECK(vk.scene_options().upscaler == render::Upscaler::Taa);
        }
        vk.set_temporal_view(camera.view(), camera.projection(desc.width, desc.height, 1000.0f));
        const glm::vec4 clear = number < 30 ? glm::vec4(1, 0, 0, 1)
                              : number == 30 ? glm::vec4(0, 1, 0, 1) : glm::vec4(0, 0, 1, 1);
        vk.begin_scene(*frame, clear);
        if (number == 29) REQUIRE(vk.request_screenshot(before));
        if (number == 30) REQUIRE(vk.request_screenshot(failed));
        if (number == 31) REQUIRE(vk.request_screenshot(recovered));
        const auto missed = vk.frame_gen_stats().skipped_no_image;
        REQUIRE(vk.end_frame(*frame).submitted);
        REQUIRE_FALSE(vk.device_lost());
        if (number == 30) CHECK_FALSE(vk.active_upscaler_provider());
        if (number == 30 || number == 31) CHECK_FALSE(vk.frame_generated());
        if (options.frame_gen && (number == 29 || number == 32) && missed == vk.frame_gen_stats().skipped_no_image)
            CHECK(vk.frame_generated());
    }
    REQUIRE(vk.wait_idle());
    core::file_writer().flush();
    auto check_color = [&](const std::filesystem::path& path, std::size_t primary) {
        CAPTURE(primary);
        auto image = app::read_window_icon(path);
        REQUIRE(image);
        const auto& pixels = image->mips.front();
        // The last sample is outside the scene's pixel extent at 75% scale.
        for (const std::size_t tenth : {1u, 5u, 9u}) {
            CAPTURE(tenth);
            const std::size_t x = image->width * tenth / 10;
            const std::size_t y = image->height * tenth / 10;
            for (std::size_t c = 0; c < 3; ++c) {
                CAPTURE(c);
                const auto value = std::to_integer<unsigned>(pixels.at(4 * (y * image->width + x) + c));
                if (c == primary) CHECK(value >= 220u);
                else CHECK(value <= 35u);
            }
        }
    };
    check_color(before, 0);
    check_color(failed, 1);
    check_color(recovered, 2);
}

TEST_CASE("Vulkan renderer: swapchain replacement, screenshot retirement and surface loss"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir dir("swapchain");
    struct ResetPaths {
        ~ResetPaths() {
            core::file_writer().flush();
            platform::set_data_dir_for_tests({});
        }
    } reset;
    platform::set_data_dir_for_tests(dir.path());
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 320;
    desc.height = 240;
    platform::Window window(desc);
    render::VkContext vk(window, true);
    render::SceneOptions options;
    options.light_shadows = 0;
    options.shadow_size = 512;
    vk.set_scene_options(options, shaders);
    auto draw = [&] {
        REQUIRE(window.poll_events());
        auto frame = vk.begin_frame(glm::vec4(0.25f, 0.5f, 0.75f, 1.0f));
        REQUIRE(frame);
        REQUIRE(vk.end_frame(*frame).submitted);
    };
    SUBCASE("Two acquired images may still need their PNGs when the next swapchain replaces them") {
        REQUIRE(vk.can_screenshot());
        const auto first = dir.path() / "first.png";
        const auto second = dir.path() / "second.png";
        const auto extent = vk.swapchain_extent();
        REQUIRE(vk.request_screenshot(first));
        draw();
        REQUIRE(vk.request_screenshot(second, extent.width / 2));
        draw();
        vk.set_vsync(render::VkContext::Vsync::Off);
        draw();
        vk.set_vsync(render::VkContext::Vsync::On);
        for (std::uint32_t i = 0; i < vk.image_count() + render::VkContext::kFramesInFlight + 1; ++i) draw();
        REQUIRE(vk.wait_idle());
        core::file_writer().flush();
        auto full = app::read_window_icon(first);
        auto small = app::read_window_icon(second);
        REQUIRE(full);
        REQUIRE(small);
        CHECK(full->width == extent.width);
        CHECK(full->height == extent.height);
        CHECK(small->width <= extent.width / 2);
        CHECK(full->mips.front().at(3) == std::byte{0xff});
        CHECK_FALSE(vk.device_lost());
    }
    SUBCASE("Two automatic names in a row keep both captures") {
        const auto shots = dir.path() / "shots";
        for (int i = 0; i < 2; ++i) {
            REQUIRE(vk.request_screenshot(shots, 0, render::VkContext::ScreenshotMode::Automatic));
            draw();
        }
        REQUIRE(vk.wait_idle());
        core::file_writer().flush();
        std::size_t count = 0;
        for (const auto& entry : std::filesystem::directory_iterator(shots))
            if (entry.path().extension() == ".png") ++count;
        CHECK(count == 2);
    }
    SUBCASE("Surface loss before acquiring an image requests a renderer restart") {
        LoseSurface loss(true);
        CHECK_FALSE(vk.begin_frame_commands());
        CHECK(vk.restart_requested());
    }
    SUBCASE("Surface loss after submit drains the readback before retirement") {
        const auto path = dir.path() / "last.png";
        REQUIRE(vk.request_screenshot(path));
        auto frame = vk.begin_frame(glm::vec4(1.0f));
        REQUIRE(frame);
        LoseSurface loss(false);
        const auto result = vk.end_frame(*frame);
        CHECK(result.submitted);
        CHECK_FALSE(result.presented);
        CHECK(vk.restart_requested());
        core::file_writer().flush();
        CHECK(std::filesystem::exists(path));
    }
}
