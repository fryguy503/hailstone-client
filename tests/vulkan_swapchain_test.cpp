// Hidden-window integration with synthetic surface errors. No game files or broker required.
#include <doctest/doctest.h>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <memory>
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
    static inline unsigned present_calls;
    static inline unsigned fail_present;

    static VKAPI_ATTR VkResult VKAPI_CALL on_acquire(VkDevice, VkSwapchainKHR, std::uint64_t, VkSemaphore,
                                                     VkFence, std::uint32_t*) {
        return VK_ERROR_SURFACE_LOST_KHR;
    }
    static VKAPI_ATTR VkResult VKAPI_CALL on_present(VkQueue queue, const VkPresentInfoKHR* info) {
        // The real presentation consumes its semaphore. Simulate a surface loss reported on return.
        const VkResult r = present(queue, info);
        ++present_calls;
        return present_calls == fail_present && (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR)
                   ? VK_ERROR_SURFACE_LOST_KHR : r;
    }
    explicit LoseSurface(bool at_acquire, unsigned nth_present = 1) {
        acquire = vkAcquireNextImageKHR;
        present = vkQueuePresentKHR;
        present_calls = 0;
        fail_present = nth_present;
        if (at_acquire) vkAcquireNextImageKHR = &on_acquire;
        else vkQueuePresentKHR = &on_present;
    }
    ~LoseSurface() {
        vkAcquireNextImageKHR = acquire;
        vkQueuePresentKHR = present;
    }
};

// An upscaler as a renderer has built in: it fills its output with green and the frames between with blue, until it
// makes no more of those.
struct FillUpscaler final : hailstone::render::UpscalerProvider {
    unsigned evaluated = 0, asked = 0, between = 0, most_between;
    VkExtent2D render{}, view{};

    explicit FillUpscaler(unsigned most) : UpscalerProvider("fill", "Fill"), most_between(most) {}
    float max_upscale() const override { return 2.0f; }
    bool create(const HailstoneUpscalerDevice&) override { return true; }
    bool resize(VkExtent2D from, VkExtent2D to) override {
        render = from;
        view = to;
        return true;
    }
    bool evaluate(const HailstoneUpscalerFrame& f) override {
        fill(static_cast<VkCommandBuffer>(f.command_buffer), reinterpret_cast<VkImage>(f.output.image), {{0, 1, 0, 1}});
        ++evaluated;
        return true;
    }
    bool interpolates() const override { return true; }
    bool interpolate(const InBetween& b) override {
        ++asked;
        if (between == most_between) return false;
        ++between;
        CHECK(b.previous != b.current);
        fill(b.commands, b.output, {{0, 0, 1, 1}});
        return true;
    }
    static void fill(VkCommandBuffer cmd, VkImage image, VkClearColorValue color) {
        const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_GENERAL, &color, 1, &whole);
    }
};

} // namespace

using namespace hailstone;

TEST_CASE("Vulkan renderer: a built-in upscaler's limit and its own frames between"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir dir("built-in-upscaler");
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
    constexpr unsigned kBetween = 3;
    auto owned = std::make_unique<FillUpscaler>(kBetween);
    const FillUpscaler& own = *owned;
    render::VkContext vk(window, true, std::move(owned));
    REQUIRE(vk.upscaler_provider());
    render::SceneOptions options;
    options.light_shadows = 0;
    options.shadow_size = 512;
    options.upscaler = render::Upscaler::External;
    options.render_scale = 0.4f; // 2.5 times: more than it does
    options.frame_gen = true;
    options.dither = options.ambient_occlusion = options.distance_blur = false;
    options.bloom = options.sharpness = 0.0f;
    vk.set_scene_options(options, shaders);
    REQUIRE(vk.can_screenshot());
    const render::FlyCamera camera;
    const auto its = dir.path() / "its.png", clients = dir.path() / "clients.png";
    vk.screenshot_generated(true);
    unsigned generated = 0;
    for (int number = 1; number <= 24 && generated <= kBetween; ++number) {
        CAPTURE(number);
        REQUIRE(window.poll_events());
        auto frame = vk.begin_frame_commands();
        REQUIRE(frame);
        REQUIRE(vk.temporal());
        REQUIRE(vk.active_upscaler_provider());
        vk.set_temporal_view(camera.view(), camera.projection(desc.width, desc.height, 1000.0f));
        vk.begin_scene(*frame, glm::vec4(1, 0, 0, 1));
        if (generated == 1) REQUIRE(vk.request_screenshot(its));
        if (generated == kBetween) REQUIRE(vk.request_screenshot(clients));
        const auto outcome = vk.end_frame(*frame);
        REQUIRE(outcome.submitted);
        REQUIRE_FALSE(vk.device_lost());
        generated += outcome.generated ? 1u : 0u;
        core::file_writer().flush();
    }
    CHECK(own.view.width > 0);
    CHECK(own.render.width * 2 == own.view.width);
    CHECK(own.render.height * 2 == own.view.height);
    CHECK(own.evaluated > kBetween);
    CHECK(own.between == kBetween);
    CHECK(own.asked > kBetween); // and the client makes the next ones
    REQUIRE(generated > kBetween);
    REQUIRE(vk.wait_idle());
    core::file_writer().flush();
    const auto middle = [](const std::filesystem::path& path) {
        const auto image = app::read_window_icon(path);
        REQUIRE(image);
        const std::size_t at = 4 * (image->height / 2 * std::size_t{image->width} + image->width / 2);
        std::array<unsigned, 3> rgb{};
        for (std::size_t c = 0; c < 3; ++c) rgb[c] = std::to_integer<unsigned>(image->mips.front().at(at + c));
        return rgb;
    };
    const auto blue = middle(its), green = middle(clients);
    CHECK(blue[2] > 200u);
    CHECK(blue[1] < 35u);
    CHECK(green[1] > 150u);
    CHECK(green[2] < 35u);
}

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
        const auto outcome = vk.end_frame(*frame);
        REQUIRE(outcome.submitted);
        REQUIRE_FALSE(vk.device_lost());
        if (number == 30) CHECK_FALSE(vk.active_upscaler_provider());
        if (number == 30 || number == 31) CHECK_FALSE(outcome.generated);
        if (options.frame_gen && (number == 29 || number == 32) && missed == vk.frame_gen_stats().skipped_no_image)
            CHECK(outcome.generated);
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
    SUBCASE("A failed real presentation preserves the extra image already accepted") {
        options.upscaler = render::Upscaler::Taa;
        options.frame_gen = true;
        options.dither = options.ambient_occlusion = options.distance_blur = false;
        options.bloom = options.sharpness = 0.0f;
        vk.set_scene_options(options, shaders);
        const render::FlyCamera camera;
        const auto frame_with_generation = [&]() -> render::FrameOutcome {
            REQUIRE(window.poll_events());
            const auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            REQUIRE(vk.frame_gen_active());
            vk.set_temporal_view(camera.view(), camera.projection(desc.width, desc.height, 1000.0f));
            vk.begin_scene(*frame, glm::vec4(0.25f, 0.5f, 0.75f, 1.0f));
            return vk.end_frame(*frame);
        };
        bool synthesized = false;
        SUBCASE("The first frame repeats its real image") {}
        SUBCASE("A settled temporal history produces an in-between image") {
            synthesized = true;
            REQUIRE(frame_with_generation().images() == 2);
            REQUIRE(frame_with_generation().generated);
        }
        LoseSurface loss(false, 2);
        const auto outcome = frame_with_generation();
        REQUIRE(LoseSurface::present_calls == 2);
        CHECK(outcome.submitted);
        CHECK_FALSE(outcome.presented);
        CHECK(outcome.generated == synthesized);
        CHECK(outcome.repeated == !synthesized);
        CHECK(outcome.images() == 1);
        CHECK(vk.restart_requested());
    }
    SUBCASE("Frame sinks take the real image while generated screenshots are selected") {
        options.upscaler = render::Upscaler::Taa;
        options.frame_gen = true;
        options.dither = options.ambient_occlusion = options.distance_blur = false;
        options.bloom = options.sharpness = 0.0f;
        vk.set_scene_options(options, shaders);
        const render::FlyCamera camera;
        const auto frame_with_color = [&](float value) -> render::FrameOutcome {
            REQUIRE(window.poll_events());
            const auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            REQUIRE(vk.frame_gen_active());
            vk.set_temporal_view(camera.view(), camera.projection(desc.width, desc.height, 1000.0f));
            vk.begin_scene(*frame, glm::vec4(value, value, value, 1.0f));
            return vk.end_frame(*frame);
        };
        const auto capture = [&](float value, bool generated_screenshots) {
            vk.screenshot_generated(generated_screenshots);
            std::array<unsigned, 3> center{};
            bool called = false;
            bool returned = false;
            REQUIRE(vk.request_frame([&](std::vector<std::byte> rgba, std::uint32_t width, std::uint32_t height) {
                CHECK_FALSE(returned);
                CHECK_FALSE(called);
                called = true;
                REQUIRE(width == 160);
                REQUIRE(height == 120);
                REQUIRE(rgba.size() == std::size_t{width} * height * 4);
                const auto pixel = 4 * (std::size_t{height / 2} * width + width / 2);
                for (std::size_t c = 0; c < center.size(); ++c)
                    center[c] = std::to_integer<unsigned>(rgba[pixel + c]);
                CHECK(rgba[pixel + 3] == std::byte{0xff});
            }, 160));
            const auto outcome = frame_with_color(value);
            returned = true;
            REQUIRE(called);
            CHECK(outcome.presented);
            return std::pair{center, outcome};
        };
        const auto reference = capture(0.30f, false);
        REQUIRE(reference.second.repeated);
        REQUIRE(frame_with_color(0.25f).generated);
        const auto selected = capture(0.30f, true);
        CHECK(selected.second.generated);
        // Compare against this surface's actual byte encoding. Keep the preceding colour close enough
        // that frame synthesis blends it instead of classifying the difference as a disocclusion.
        for (std::size_t c = 0; c < reference.first.size(); ++c) {
            const auto a = reference.first[c], b = selected.first[c];
            CHECK((a > b ? a - b : b - a) <= 1u);
        }
        CHECK_FALSE(vk.device_lost());
    }
}
