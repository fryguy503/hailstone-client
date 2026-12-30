// Hidden-window integration with synthetic surface errors. No game files or broker required.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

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

struct OutOfDatePresent {
    static inline PFN_vkQueuePresentKHR present;
    static inline VkDevice device;
    static inline VkQueue queue;
    static inline VkFence app_fence;
    static inline bool redirected;
    static inline bool done;
    static inline std::vector<VkFence> dummies;

    static VKAPI_ATTR VkResult VKAPI_CALL on_present(VkQueue q, const VkPresentInfoKHR* info) {
        if (done) return present(q, info);
        done = true;
        const auto* fence_info = reinterpret_cast<const VkSwapchainPresentFenceInfoKHR*>(info->pNext);
        if (!fence_info || fence_info->sType != VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR ||
            fence_info->swapchainCount != 1 || !fence_info->pFences || !fence_info->pFences[0])
            return present(q, info);
        VkFence dummy = VK_NULL_HANDLE;
        VkFenceCreateInfo create{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (vkCreateFence(device, &create, nullptr, &dummy) != VK_SUCCESS) return present(q, info);
        dummies.push_back(dummy);
        app_fence = fence_info->pFences[0];
        VkSwapchainPresentFenceInfoKHR copy = *fence_info;
        copy.pFences = &dummy;
        VkPresentInfoKHR cloned = *info;
        cloned.pNext = &copy;
        const VkResult r = present(q, &cloned);
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return r;
        redirected = true;
        queue = q;
        return VK_ERROR_OUT_OF_DATE_KHR;
    }
    explicit OutOfDatePresent(VkDevice d) {
        present = vkQueuePresentKHR;
        device = d;
        queue = VK_NULL_HANDLE;
        app_fence = VK_NULL_HANDLE;
        redirected = done = false;
        dummies.clear();
        vkQueuePresentKHR = &on_present;
    }
    // Without the repair teardown waits forever on the app fence the driver never signals. Signal it so the test
    // reports its failed checks instead of hanging.
    void signal_app_fence() const {
        if (!app_fence || !queue) return;
        VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        vkQueueSubmit2(queue, 1, &submit, app_fence);
    }
    // Dummy fences belong to the real presentations; destroy them once the device is idle so validation sees no leak.
    void release_dummies(VkDevice d) {
        if (dummies.empty()) return;
        vkDeviceWaitIdle(d);
        for (VkFence f : dummies) vkDestroyFence(d, f, nullptr);
        dummies.clear();
    }
    ~OutOfDatePresent() { vkQueuePresentKHR = present; }
};

struct AllOutOfDatePresent {
    static inline PFN_vkQueuePresentKHR present;
    static inline VkDevice device;
    static inline unsigned redirected;
    static inline std::vector<VkFence> dummies;

    static VKAPI_ATTR VkResult VKAPI_CALL on_present(VkQueue q, const VkPresentInfoKHR* info) {
        const auto* fence_info = reinterpret_cast<const VkSwapchainPresentFenceInfoKHR*>(info->pNext);
        if (!fence_info || fence_info->sType != VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR ||
            fence_info->swapchainCount != 1 || !fence_info->pFences || !fence_info->pFences[0])
            return present(q, info);
        VkFence dummy = VK_NULL_HANDLE;
        VkFenceCreateInfo create{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (vkCreateFence(device, &create, nullptr, &dummy) != VK_SUCCESS) return present(q, info);
        dummies.push_back(dummy);
        VkSwapchainPresentFenceInfoKHR copy = *fence_info;
        copy.pFences = &dummy;
        VkPresentInfoKHR cloned = *info;
        cloned.pNext = &copy;
        const VkResult r = present(q, &cloned);
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return r;
        ++redirected;
        return VK_ERROR_OUT_OF_DATE_KHR;
    }
    explicit AllOutOfDatePresent(VkDevice d) {
        present = vkQueuePresentKHR;
        device = d;
        redirected = 0;
        dummies.clear();
        vkQueuePresentKHR = &on_present;
    }
    void release_dummies(VkDevice d) {
        if (dummies.empty()) return;
        vkDeviceWaitIdle(d);
        for (VkFence f : dummies) vkDestroyFence(d, f, nullptr);
        dummies.clear();
    }
    ~AllOutOfDatePresent() { vkQueuePresentKHR = present; }
};

// Counts swapchains created and destroyed and checks that every destruction happens before the device and surface go.
struct WsiLifetime {
    static inline PFN_vkCreateSwapchainKHR create;
    static inline PFN_vkDestroySwapchainKHR destroy;
    static inline PFN_vkDestroyDevice destroy_device;
    static inline PFN_vkDestroySurfaceKHR destroy_surface;
    static inline std::vector<VkSwapchainKHR> created;
    static inline std::vector<VkSwapchainKHR> destroyed;
    static inline std::size_t destroys_at_device;
    static inline std::size_t destroys_at_surface;

    static VKAPI_ATTR VkResult VKAPI_CALL on_create(VkDevice d, const VkSwapchainCreateInfoKHR* info,
                                                    const VkAllocationCallbacks* alloc, VkSwapchainKHR* out) {
        const VkResult r = create(d, info, alloc, out);
        if (r == VK_SUCCESS) created.push_back(*out);
        return r;
    }
    static VKAPI_ATTR void VKAPI_CALL on_destroy(VkDevice d, VkSwapchainKHR chain, const VkAllocationCallbacks* alloc) {
        destroyed.push_back(chain);
        destroy(d, chain, alloc);
    }
    static VKAPI_ATTR void VKAPI_CALL on_destroy_device(VkDevice d, const VkAllocationCallbacks* alloc) {
        destroys_at_device = destroyed.size();
        destroy_device(d, alloc);
    }
    static VKAPI_ATTR void VKAPI_CALL on_destroy_surface(VkInstance i, VkSurfaceKHR surface,
                                                         const VkAllocationCallbacks* alloc) {
        destroys_at_surface = destroyed.size();
        destroy_surface(i, surface, alloc);
    }
    WsiLifetime() {
        create = vkCreateSwapchainKHR;
        destroy = vkDestroySwapchainKHR;
        destroy_device = vkDestroyDevice;
        destroy_surface = vkDestroySurfaceKHR;
        created.clear();
        destroyed.clear();
        destroys_at_device = destroys_at_surface = 0;
        vkCreateSwapchainKHR = &on_create;
        vkDestroySwapchainKHR = &on_destroy;
        vkDestroyDevice = &on_destroy_device;
        vkDestroySurfaceKHR = &on_destroy_surface;
    }
    ~WsiLifetime() {
        vkCreateSwapchainKHR = create;
        vkDestroySwapchainKHR = destroy;
        vkDestroyDevice = destroy_device;
        vkDestroySurfaceKHR = destroy_surface;
    }
};

struct CountDeviceWaitIdle {
    static inline PFN_vkDeviceWaitIdle real;
    static inline unsigned calls;
    static VKAPI_ATTR VkResult VKAPI_CALL on_wait_idle(VkDevice) {
        ++calls;
        return VK_ERROR_DEVICE_LOST;
    }
    CountDeviceWaitIdle() {
        real = vkDeviceWaitIdle;
        calls = 0;
        vkDeviceWaitIdle = &on_wait_idle;
    }
    ~CountDeviceWaitIdle() { vkDeviceWaitIdle = real; }
};

struct UnsignalledPresentFence {
    static inline PFN_vkQueuePresentKHR present;
    static inline VkDevice device;
    static inline VkQueue queue;
    static inline VkFence app_fence;
    static inline bool done;
    static inline bool redirected;
    static inline std::vector<VkFence> dummies;

    static VKAPI_ATTR VkResult VKAPI_CALL on_present(VkQueue q, const VkPresentInfoKHR* info) {
        if (done) return present(q, info);
        done = true;
        const auto* fence_info = reinterpret_cast<const VkSwapchainPresentFenceInfoKHR*>(info->pNext);
        if (!fence_info || fence_info->sType != VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR ||
            fence_info->swapchainCount != 1 || !fence_info->pFences || !fence_info->pFences[0])
            return present(q, info);
        VkFence dummy = VK_NULL_HANDLE;
        VkFenceCreateInfo create{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (vkCreateFence(device, &create, nullptr, &dummy) != VK_SUCCESS) return present(q, info);
        dummies.push_back(dummy);
        app_fence = fence_info->pFences[0];
        queue = q;
        VkSwapchainPresentFenceInfoKHR copy = *fence_info;
        copy.pFences = &dummy;
        VkPresentInfoKHR cloned = *info;
        cloned.pNext = &copy;
        const VkResult r = present(q, &cloned);
        if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) redirected = true;
        return r;
    }
    explicit UnsignalledPresentFence(VkDevice d) {
        present = vkQueuePresentKHR;
        device = d;
        queue = VK_NULL_HANDLE;
        app_fence = VK_NULL_HANDLE;
        done = redirected = false;
        dummies.clear();
        vkQueuePresentKHR = &on_present;
    }
    void release_dummies(VkDevice d) {
        if (dummies.empty()) return;
        vkDeviceWaitIdle(d);
        for (VkFence f : dummies) vkDestroyFence(d, f, nullptr);
        dummies.clear();
    }
    ~UnsignalledPresentFence() { vkQueuePresentKHR = present; }
};

struct SignalOlderFenceOnWait {
    static inline PFN_vkWaitForFences real;
    static inline PFN_vkQueueSubmit2 submit;
    static inline VkQueue queue;
    static inline VkFence target;
    static inline unsigned calls;
    static inline bool signalled;

    static VKAPI_ATTR VkResult VKAPI_CALL on_wait(VkDevice device, std::uint32_t count, const VkFence* fences,
                                                  VkBool32 wait_all, std::uint64_t timeout) {
        if (count == 1 && fences && fences[0] == target && !signalled) {
            ++calls;
            if (calls <= 3) return VK_TIMEOUT;
            VkSubmitInfo2 empty{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
            const VkResult sr = submit(queue, 1, &empty, target);
            if (sr != VK_SUCCESS) return sr;
            signalled = true;
            return real(device, 1, fences, wait_all, timeout);
        }
        return real(device, count, fences, wait_all, timeout);
    }
    SignalOlderFenceOnWait(VkQueue q, VkFence fence) {
        real = vkWaitForFences;
        submit = vkQueueSubmit2;
        queue = q;
        target = fence;
        calls = 0;
        signalled = false;
        vkWaitForFences = &on_wait;
    }
    ~SignalOlderFenceOnWait() { vkWaitForFences = real; }
};

struct ReplacePresentationFenceWait {
    static inline PFN_vkWaitForFences real;
    static inline unsigned calls;
    static VKAPI_ATTR VkResult VKAPI_CALL on_wait(VkDevice device, std::uint32_t count, const VkFence* fences,
                                                  VkBool32 wait_all, std::uint64_t timeout) {
        ++calls;
        if (calls <= 2) return VK_TIMEOUT;
        if (calls == 3) return VK_ERROR_DEVICE_LOST;
        return real(device, count, fences, wait_all, timeout);
    }
    ReplacePresentationFenceWait() {
        real = vkWaitForFences;
        calls = 0;
        vkWaitForFences = &on_wait;
    }
    ~ReplacePresentationFenceWait() { vkWaitForFences = real; }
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

TEST_CASE("Vulkan renderer: fast upscale renders below 100% and switches without Apply"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir dir("fast-upscale");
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
    options.upscaler = render::Upscaler::Fsr1;
    options.render_scale = 0.75f;
    options.dither = options.ambient_occlusion = options.distance_blur = false;
    options.bloom = 0.0f;
    REQUIRE(vk.can_screenshot());
    const auto render = [&](const char* name) {
        const auto path = dir.path() / name;
        vk.set_scene_options(options, shaders);
        CHECK(vk.scene_options().fast_upscale == options.fast_upscale);
        for (int number = 0; number < 3; ++number) {
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame(glm::vec4(1, 0, 0, 1));
            REQUIRE(frame);
            // Thin darker bars: EASU, the bilinear stretch and RCAS each leave other pixels at their edges.
            VkClearAttachment bar{};
            bar.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            bar.clearValue.color = {{0.25f, 0.0f, 0.0f, 1.0f}};
            for (std::uint32_t x = frame->extent.width / 4; x < frame->extent.width * 2 / 5; x += 7) {
                const VkClearRect rect{{{static_cast<std::int32_t>(x), 0}, {2, frame->extent.height}}, 0, 1};
                vkCmdClearAttachments(frame->cmd, 1, &bar, 1, &rect);
            }
            if (number == 2) REQUIRE(vk.request_screenshot(path));
            REQUIRE(vk.end_frame(*frame).submitted);
            REQUIRE_FALSE(vk.device_lost());
        }
        REQUIRE(vk.wait_idle());
        core::file_writer().flush();
        auto image = app::read_window_icon(path);
        REQUIRE(image);
        const auto& pixels = image->mips.front();
        for (const std::size_t tenth : {1u, 5u, 9u}) {
            const std::size_t x = image->width * tenth / 10;
            const std::size_t y = image->height * tenth / 10;
            for (std::size_t c = 0; c < 3; ++c) {
                const auto value = std::to_integer<unsigned>(pixels.at(4 * (y * image->width + x) + c));
                if (c == 0) CHECK(value >= 220u);
                else CHECK(value <= 35u);
            }
        }
        return pixels;
    };
    options.fast_upscale = false;
    options.sharpness = 0.5f;
    const auto fsr1 = render("fsr1.png");
    options.fast_upscale = true;
    options.sharpness = 0.5f;
    const auto fast_sharp = render("fast-sharp.png");
    options.fast_upscale = true;
    options.sharpness = 0.0f;
    const auto fast_soft = render("fast-soft.png");
    options.fast_upscale = false;
    options.sharpness = 0.5f;
    const auto fsr1_again = render("fsr1-again.png");
    CHECK(fsr1 == fsr1_again);
    CHECK(fast_sharp != fsr1);
    CHECK(fast_soft != fsr1);
    CHECK(fast_soft != fast_sharp);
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
    SUBCASE("A resize waits for the frame fences instead of waiting for the whole device") {
        // Leave the idle cache behind: otherwise the old wait_idle() could return without calling the device.
        draw();
        CountDeviceWaitIdle guard;
        vk.set_vsync(render::VkContext::Vsync::Off);
        REQUIRE(window.poll_events());
        const auto frame = vk.begin_frame(glm::vec4(0.25f, 0.5f, 0.75f, 1.0f));
        REQUIRE(frame);
        const auto outcome = vk.end_frame(*frame);
        CHECK(CountDeviceWaitIdle::calls == 0);
        CHECK(outcome.submitted);
        CHECK(outcome.presented);
        CHECK_FALSE(vk.device_lost());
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

TEST_CASE("Vulkan renderer: an OUT_OF_DATE present fence that never signals does not stall replacement"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir dir("swapchain-oud");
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
    auto vk = std::make_unique<render::VkContext>(window, true);
    render::SceneOptions options;
    options.light_shadows = 0;
    options.shadow_size = 512;
    vk->set_scene_options(options, shaders);
    OutOfDatePresent oud(vk->device());
    const auto draw = [&]() -> std::optional<render::FrameOutcome> {
        if (!window.poll_events()) return std::nullopt;
        auto frame = vk->begin_frame(glm::vec4(0.25f, 0.5f, 0.75f, 1.0f));
        if (!frame) return std::nullopt;
        return vk->end_frame(*frame);
    };
    const auto first = draw();
    CHECK(first.has_value());
    CHECK(OutOfDatePresent::redirected);
    if (first) {
        CHECK(first->submitted);
        CHECK_FALSE(first->presented);
    }
    bool ok = first.has_value() && OutOfDatePresent::redirected && first->submitted;
    for (int i = 0; i < 14 && ok; ++i) {
        vk->set_vsync(i % 2 == 0 ? render::VkContext::Vsync::Off : render::VkContext::Vsync::On);
        const auto outcome = draw();
        if (!outcome) {
            CHECK(outcome.has_value());
            CHECK_FALSE(vk->restart_requested());
            CHECK_FALSE(vk->device_lost());
            ok = false;
            break;
        }
        CHECK(outcome->submitted);
        CHECK(outcome->presented);
        CHECK_FALSE(vk->restart_requested());
        CHECK_FALSE(vk->device_lost());
        ok = outcome->submitted && outcome->presented && !vk->restart_requested() && !vk->device_lost();
    }
    if (!ok) oud.signal_app_fence();
    CHECK(ok);
    oud.release_dummies(vk->device());
    const auto teardown_start = std::chrono::steady_clock::now();
    vk.reset();
    const auto teardown = std::chrono::steady_clock::now() - teardown_start;
    CHECK(teardown < std::chrono::milliseconds(900));
}

TEST_CASE("Vulkan renderer: an unsignalled presentation fence on reuse gets a fresh fence"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir dir("swapchain-reuse-fence");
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
    auto vk = std::make_unique<render::VkContext>(window, true);
    render::SceneOptions options;
    options.light_shadows = 0;
    options.shadow_size = 512;
    vk->set_scene_options(options, shaders);
    UnsignalledPresentFence stale(vk->device());
    WsiLifetime lifetime;
    auto draw = [&]() -> std::pair<std::optional<render::FrameInfo>, std::optional<render::FrameOutcome>> {
        if (!window.poll_events()) return {std::nullopt, std::nullopt};
        auto frame = vk->begin_frame(glm::vec4(0.25f, 0.5f, 0.75f, 1.0f));
        if (!frame) return {std::nullopt, std::nullopt};
        return {frame, vk->end_frame(*frame)};
    };
    const auto first = draw();
    REQUIRE(first.first.has_value());
    REQUIRE(first.second.has_value());
    CHECK(UnsignalledPresentFence::redirected);
    CHECK(first.second->submitted);
    CHECK(first.second->presented);
    const std::uint32_t first_image = first.first->image_index;
    const auto second = draw();
    REQUIRE(second.first.has_value());
    REQUIRE(second.second.has_value());
    CHECK(second.first->image_index != first_image);
    CHECK(second.second->presented);
    bool tried = false;
    for (unsigned i = 0; i < 16 && !tried; ++i) {
        if (!window.poll_events()) break;
        auto frame = vk->begin_frame(glm::vec4(0.25f, 0.5f, 0.75f, 1.0f));
        REQUIRE(frame);
        if (frame->image_index != first_image) {
            CHECK(vk->end_frame(*frame).presented);
            continue;
        }
        tried = true;
        {
            ReplacePresentationFenceWait wait;
            const auto outcome = vk->end_frame(*frame);
            CHECK(ReplacePresentationFenceWait::calls == 1);
            CHECK(outcome.submitted);
            CHECK(outcome.presented);
            CHECK_FALSE(vk->device_lost());
            CHECK_FALSE(vk->restart_requested());
        }
    }
    CHECK(tried);
    REQUIRE(stale.app_fence != VK_NULL_HANDLE);
    REQUIRE(stale.queue != VK_NULL_HANDLE);
    stale.release_dummies(vk->device());
    {
        SignalOlderFenceOnWait wait_for_older(stale.queue, stale.app_fence);
        const auto teardown_start = std::chrono::steady_clock::now();
        vk.reset();
        const auto teardown = std::chrono::steady_clock::now() - teardown_start;
        CHECK(wait_for_older.signalled);
        CHECK(wait_for_older.calls == 4);
        CHECK(teardown < std::chrono::milliseconds(2000));
    }
    CHECK(WsiLifetime::destroyed.size() == 1);
    CHECK(WsiLifetime::destroys_at_device == 1);
    CHECK(WsiLifetime::destroys_at_surface == 1);
}

TEST_CASE("Vulkan renderer: final teardown destroys every quarantined swapchain before device and surface"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir dir("swapchain-teardown-may-stall");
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
    auto vk = std::make_unique<render::VkContext>(window, true);
    render::SceneOptions options;
    options.light_shadows = 0;
    options.shadow_size = 512;
    vk->set_scene_options(options, shaders);
    AllOutOfDatePresent oud(vk->device());
    WsiLifetime lifetime;
    for (int i = 0; i < 5; ++i) {
        vk->set_vsync(i % 2 == 0 ? render::VkContext::Vsync::Off : render::VkContext::Vsync::On);
        REQUIRE(window.poll_events());
        auto frame = vk->begin_frame(glm::vec4(0.25f, 0.5f, 0.75f, 1.0f));
        REQUIRE(frame);
        const auto outcome = vk->end_frame(*frame);
        CHECK(outcome.submitted);
        CHECK_FALSE(outcome.presented);
        CHECK_FALSE(vk->restart_requested());
    }
    CHECK(oud.redirected >= 5);
    CHECK(WsiLifetime::created.size() >= 3);
    oud.release_dummies(vk->device());
    const auto teardown_start = std::chrono::steady_clock::now();
    vk.reset();
    const auto teardown = std::chrono::steady_clock::now() - teardown_start;
    CHECK(teardown < std::chrono::milliseconds(900));
    const std::size_t total = 1 + WsiLifetime::created.size();
    CHECK(WsiLifetime::destroyed.size() == total);
    for (VkSwapchainKHR chain : WsiLifetime::created)
        CHECK(std::count(WsiLifetime::destroyed.begin(), WsiLifetime::destroyed.end(), chain) == 1);
    auto unique = WsiLifetime::destroyed;
    std::sort(unique.begin(), unique.end());
    CHECK(std::adjacent_find(unique.begin(), unique.end()) == unique.end());
    CHECK(WsiLifetime::destroys_at_device == total);
    CHECK(WsiLifetime::destroys_at_surface == total);
}

TEST_CASE("Vulkan renderer: renderer restart after twelve quarantined chains destroys all swapchains first"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir dir("swapchain-restart-quarantine");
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
    auto vk = std::make_unique<render::VkContext>(window, true);
    render::SceneOptions options;
    options.light_shadows = 0;
    options.shadow_size = 512;
    vk->set_scene_options(options, shaders);
    AllOutOfDatePresent oud(vk->device());
    WsiLifetime lifetime;
    unsigned draws = 0;
    for (; draws < 16 && !vk->restart_requested(); ++draws) {
        if (!window.poll_events()) break;
        auto frame = vk->begin_frame(glm::vec4(0.25f, 0.5f, 0.75f, 1.0f));
        if (!frame) continue;
        CHECK(vk->end_frame(*frame).submitted);
    }
    CHECK(vk->restart_requested());
    CHECK(draws <= 16);
    CHECK(WsiLifetime::created.size() >= 12);
    oud.release_dummies(vk->device());
    const auto teardown_start = std::chrono::steady_clock::now();
    vk.reset();
    const auto teardown = std::chrono::steady_clock::now() - teardown_start;
    CHECK(teardown < std::chrono::milliseconds(900));
    const std::size_t total = 1 + WsiLifetime::created.size();
    CHECK(WsiLifetime::destroyed.size() == total);
    for (VkSwapchainKHR chain : WsiLifetime::created)
        CHECK(std::count(WsiLifetime::destroyed.begin(), WsiLifetime::destroyed.end(), chain) == 1);
    auto unique = WsiLifetime::destroyed;
    std::sort(unique.begin(), unique.end());
    CHECK(std::adjacent_find(unique.begin(), unique.end()) == unique.end());
    CHECK(WsiLifetime::destroys_at_device == total);
    CHECK(WsiLifetime::destroys_at_surface == total);
}
