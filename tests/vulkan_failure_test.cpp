#include <doctest/doctest.h>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <utility>
#include <vector>

#include "platform/paths.h"
#include "platform/window.h"
#include "render/gpu.h"
#include "render/object_renderer.h"
#include "render/vk_util.h"
#include "scratch_dir.h"

using namespace hailstone;

TEST_CASE("Vulkan renderer: failed cache creation never publishes a poisoned handle") {
    VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    VkPipelineCache cache{};
    int calls = 0;
    const auto sentinel = (VkPipelineCache)(std::uintptr_t{123});
    auto fail = [&](const auto* ci, VkPipelineCache* out) {
        ++calls;
        if (calls == 2) {
            CHECK(ci->initialDataSize == 0);
            CHECK(ci->pInitialData == nullptr);
        }
        *out = sentinel;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    };
    SUBCASE("Empty input") {
        CHECK(render::create_optional_cache(cache, info, fail) == VK_ERROR_OUT_OF_HOST_MEMORY);
        CHECK(calls == 1);
        CHECK(cache == VK_NULL_HANDLE);
    }
    SUBCASE("Rejected data, then failed empty retry") {
        info.initialDataSize = 1;
        info.pInitialData = &calls;
        CHECK(render::create_optional_cache(cache, info, fail) == VK_ERROR_OUT_OF_HOST_MEMORY);
        CHECK(calls == 2);
        CHECK(cache == VK_NULL_HANDLE);
    }
    SUBCASE("Lost device is never retried") {
        info.initialDataSize = 1;
        info.pInitialData = &calls;
        auto lose = [&](const auto* ci, auto* out) {
            fail(ci, out);
            return VK_ERROR_DEVICE_LOST;
        };
        CHECK(render::create_optional_cache(cache, info, lose) == VK_ERROR_DEVICE_LOST);
        CHECK(cache == VK_NULL_HANDLE);
        CHECK(calls == 1);
    }
}

TEST_CASE("Vulkan renderer: recovery keeps sampling and shadow allocations bounded") {
    render::SceneOptions saved;
    saved.msaa = 4;
    saved.frame_gen = true;
    saved.upscaler = render::Upscaler::Fsr3;
    saved.shadow_size = 8192;
    saved.light_shadow_size = 1024;
    auto trial = saved;
    trial.limit_after_device_loss();
    CHECK(trial.msaa == 1);
    CHECK_FALSE(trial.frame_gen);
    CHECK(trial.upscaler == render::Upscaler::Fsr1);
    CHECK(trial.shadow_size == 2048);
    CHECK(trial.light_shadow_size == 512);
    CHECK(trial.light_shadows == 4);
    CHECK(saved.msaa == 4);
    trial.shadow_size = trial.light_shadows = 0;
    trial.limit_after_device_loss();
    CHECK(trial.shadow_size == 0);
    CHECK(trial.light_shadows == 0);
}

namespace {

template <class Function> struct Replace {
    Function& slot;
    Function original;
    Replace(Function& fn, Function stub) : slot(fn), original(std::exchange(fn, stub)) {}
    ~Replace() { slot = original; }
};

struct Inject {
    static inline unsigned waits, released, attempts;
    static inline bool premature;
    static inline PFN_vkQueueWaitIdle wait;
    static inline PFN_vkWaitForFences real_wait;
    static VKAPI_ATTR VkResult VKAPI_CALL timeout_once(VkDevice d, std::uint32_t count, const VkFence* fences,
                                                       VkBool32 all, std::uint64_t timeout) {
        if (++attempts == 1) return VK_TIMEOUT;
        return real_wait(d, count, fences, all, timeout);
    }
    static VKAPI_ATTR VkResult VKAPI_CALL fail_sampler(VkDevice, const VkSamplerCreateInfo*,
                                                        const VkAllocationCallbacks*, VkSampler* out) {
        *out = (VkSampler)(std::uintptr_t{1});
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    static VKAPI_ATTR VkResult VKAPI_CALL fail_status(VkDevice, VkFence) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    static VKAPI_ATTR VkResult VKAPI_CALL not_ready(VkDevice, VkFence) { return VK_NOT_READY; }
    static inline PFN_vkCreateImageView view;
    static VKAPI_ATTR VkResult VKAPI_CALL failed_idle(VkDevice) { return VK_ERROR_OUT_OF_HOST_MEMORY; }
    static VKAPI_ATTR VkResult VKAPI_CALL confirm(VkQueue queue) {
        ++waits;
        premature = released != 0;
        return wait(queue);
    }
    static VKAPI_ATTR VkResult VKAPI_CALL failed_fence(VkDevice, std::uint32_t, const VkFence*, VkBool32, std::uint64_t) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    static VKAPI_ATTR VkResult VKAPI_CALL failed_submit(VkQueue, std::uint32_t, const VkSubmitInfo2*, VkFence) {
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    static VKAPI_ATTR VkResult VKAPI_CALL fail_first_array(VkDevice d, const VkImageViewCreateInfo* info,
                                                           const VkAllocationCallbacks* a, VkImageView* out) {
        if (info->viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY && ++attempts == 1)
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        return view(d, info, a, out);
    }
};

} // namespace

TEST_CASE("Vulkan renderer: upload ownership, wait failure and shadow rollback"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    test::ScratchDir data("vk_failures");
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
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    Inject::released = Inject::waits = Inject::attempts = 0;
    Inject::premature = false;
    const auto release = [] { ++Inject::released; };
    const auto record = [](VkCommandBuffer) {};
    SUBCASE("An allocation error from device wait cannot retire a pending upload") {
        REQUIRE(vk.submit_upload(record, 64, release));
        vk.retire(release);
        REQUIRE(vk.upload_staging_in_flight() == 64);
        Replace failed(vkDeviceWaitIdle, &Inject::failed_idle);
        Inject::wait = vkQueueWaitIdle;
        Replace proof(vkQueueWaitIdle, &Inject::confirm);
        REQUIRE(vk.wait_idle());
        CHECK_FALSE(Inject::premature);
        CHECK(Inject::waits == 1);
        CHECK(Inject::released == 2);
        CHECK(vk.upload_staging_in_flight() == 0);
        REQUIRE(vk.wait_idle());
        CHECK(Inject::waits == 1);
        CHECK(Inject::released == 2);
    }
    SUBCASE("A poisoned output from sampler creation cannot reach device teardown") {
        Replace fail(vkCreateSampler, &Inject::fail_sampler);
        CHECK_THROWS_AS(vk.set_scene_options({}, shaders), std::runtime_error);
    }
    SUBCASE("A timeout does not retire a submission or throw") {
        Inject::real_wait = vkWaitForFences;
        Replace timeout(vkWaitForFences, &Inject::timeout_once);
        CHECK_NOTHROW(vk.immediate_submit(record));
        CHECK(Inject::attempts == 2);
    }
    SUBCASE("Unsignalled and failed status checks both retain ownership") {
        REQUIRE(vk.submit_upload(record, 64, release));
        {
            Replace pending(vkGetFenceStatus, &Inject::not_ready);
            CHECK_NOTHROW(vk.release_finished_uploads(128));
            CHECK(Inject::released == 0);
        }
        {
            Replace fail(vkGetFenceStatus, &Inject::fail_status);
            CHECK_THROWS_AS(vk.release_finished_uploads(128), std::runtime_error);
            CHECK(Inject::released == 0);
        }
        REQUIRE(vk.wait_idle());
        CHECK(Inject::released == 1);
    }
    SUBCASE("Immediate commands are drained before returning a failed fence wait") {
        {
            Replace fail(vkWaitForFences, &Inject::failed_fence);
            Replace idle(vkDeviceWaitIdle, &Inject::failed_idle);
            Inject::wait = vkQueueWaitIdle;
            Replace proof(vkQueueWaitIdle, &Inject::confirm);
            CHECK_THROWS_AS(vk.immediate_submit(record), std::runtime_error);
            CHECK(Inject::waits == 1);
        }
        CHECK_THROWS_AS(vk.immediate_submit([](VkCommandBuffer) { throw std::runtime_error("record"); }),
                        std::runtime_error);
        CHECK_NOTHROW(vk.immediate_submit(record));
    }
    SUBCASE("A single large upload cannot exceed a wait budget indefinitely") {
        REQUIRE(vk.submit_upload(record, 128, release));
        Replace pending(vkGetFenceStatus, &Inject::not_ready);
        vk.release_finished_uploads(64);
        CHECK(vk.upload_staging_in_flight() == 0);
        CHECK(Inject::released == 1);
    }
    SUBCASE("A failed submit rolls back tracking and the next upload still works") {
        {
            Replace fail(vkQueueSubmit2, &Inject::failed_submit);
            CHECK_THROWS_AS(vk.submit_upload(record, 4096, release), std::runtime_error);
        }
        CHECK(vk.upload_staging_in_flight() == 0);
        CHECK(Inject::released == 0);
        REQUIRE(vk.submit_upload(record, 32, release));
        REQUIRE(vk.wait_idle());
        CHECK(Inject::released == 1);
    }
    SUBCASE("A failed shadow view falls back exactly once and leaves a usable scene") {
        render::SceneOptions options;
        options.shadow_size = 1024;
        options.light_shadows = 0;
        Inject::view = vkCreateImageView;
        Replace fail(vkCreateImageView, &Inject::fail_first_array);
        vk.set_scene_options(options, shaders);
        CHECK(vk.shadow_size() == 512);
        const auto generation = vk.shadow_generation();
        vk.set_scene_options(options, shaders);
        CHECK(vk.shadow_generation() == generation);
        REQUIRE(window.poll_events());
        const auto frame = vk.begin_frame_commands();
        REQUIRE(frame);
        vk.begin_scene(*frame, glm::vec4(0.0f));
        CHECK(vk.end_frame(*frame).submitted);
    }
    SUBCASE("A short texture mip uses a complete fallback before colour processing or GPU upload") {
        render::UploadBatch batch(vk);
        assets::Image image;
        image.width = image.height = 4;
        image.mips.emplace_back(64, std::byte{0xff});
        image.mips.emplace_back(12, std::byte{0xff});
        auto texture = batch.immutable_texture(image, render::TextureUse::Color);
        CHECK(texture.width == 1);
        CHECK(texture.height == 1);
        batch.submit();
        REQUIRE(vk.wait_idle());
        texture.destroy(vk.device(), vk.allocator());
    }
    SUBCASE("A failed split upload can be abandoned while unrelated staging is retried") {
        render::UploadBatch batch(vk);
        const std::array<std::byte, 48> bytes{};
        auto kept = batch.buffer(bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        {
            Replace fail(vkQueueSubmit2, &Inject::failed_submit);
            CHECK_THROWS_AS(batch.buffer_pieces(bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, 16), std::runtime_error);
        }
        CHECK(batch.staging_bytes() == bytes.size());
        batch.submit();
        auto single = batch.buffer_pieces(bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, 0);
        REQUIRE(vk.wait_idle());
        CHECK(batch.staging_bytes() == 0);
        single.destroy(vk.allocator());
        kept.destroy(vk.allocator());
    }
    SUBCASE("A buffer made piece by piece asks for each piece once, in order") {
        render::UploadBatch batch(vk);
        std::vector<std::byte> piece;
        std::vector<std::pair<std::size_t, std::size_t>> asked;
        auto target = batch.buffer_pieces(
            40,
            [&](std::size_t at, std::size_t n) {
                asked.emplace_back(at, n);
                piece.assign(n, std::byte{1});
                return std::span<const std::byte>(piece);
            },
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, 16);
        CHECK(asked == std::vector<std::pair<std::size_t, std::size_t>>{{0, 16}, {16, 16}, {32, 8}});
        CHECK(target.size == 40);
        REQUIRE(vk.wait_idle());
        target.destroy(vk.allocator());
    }
    SUBCASE("Unsubmitted staging discarded on a zone change is never queued") {
        render::UploadBatch batch(vk);
        const std::array<std::byte, 48> bytes{};
        auto target = batch.buffer(bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        CHECK(batch.staging_bytes() == bytes.size());
        batch.discard();
        CHECK(batch.staging_bytes() == 0);
        batch.submit();
        CHECK(vk.upload_staging_in_flight() == 0);
        target.destroy(vk.allocator());
    }
}
