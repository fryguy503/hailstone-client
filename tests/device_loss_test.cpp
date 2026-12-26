// Recovery from a lost GPU device (docs/research/device-loss.md): when to give up (app/device_loss.h), and that
// vk_check tells a lost device from other failures. The recovery itself (ClientApp::recover_device) needs a GPU and is
// not driven here.

#include <doctest/doctest.h>

#include <chrono>
#include <cstring>
#include <stdexcept>
#include <string>

#include "app/device_loss.h"
#include "render/device_build.h"
#include "render/device_fault.h"
#include "render/retire_queue.h"
#include "render/vk_util.h"

using namespace hailstone;
using std::chrono::seconds;
using P = app::DeviceLossPolicy;
using app::DeviceLossAction;

namespace {
struct BuildDevice {
    std::string reason;
    bool device_lost() const { return !reason.empty(); }
    const std::string& device_lost_reason() const { return reason; }
    void note_device_lost(std::string_view message) {
        if (reason.empty()) reason = message;
    }
};
} // namespace

TEST_CASE("Device loss: an interrupted zone upload stops object creation during cleanup") {
    BuildDevice device;
    int descriptors = 0;
    const bool built = render::build_for_device(device, "ZoneRenderer", [&] {
        device.note_device_lost("texture upload");
    });
    CHECK_FALSE(built);
    CHECK_FALSE(render::build_for_device(device, "ObjectRenderer", [&] { ++descriptors; }));
    CHECK(descriptors == 0);
    CHECK(device.reason == "texture upload");
}

TEST_CASE("Device loss: a failed upload fence poll leaves staging queued for teardown") {
    render::UploadTracker<int> uploads;
    uploads.submitted(1, 32);
    uploads.submitted(2, 16);
    int freed = 0;
    auto recycle = [&](int) { ++freed; };
    uploads.poll([](int) { return render::upload_complete(VK_NOT_READY); }, recycle);
    CHECK(uploads.pending() == 2);
    CHECK(freed == 0);
    BuildDevice device;
    const bool built = render::build_for_device(device, "upload", [&] {
        uploads.poll([](int id) {
            return render::upload_complete(id == 1 ? VK_SUCCESS : VK_ERROR_DEVICE_LOST);
        }, recycle);
    });
    CHECK_FALSE(built);
    CHECK(device.reason.find("vkGetFenceStatus") != std::string::npos);
    CHECK(freed == 1);
    CHECK(uploads.pending() == 1);
    CHECK(uploads.bytes_in_flight() == 16);
    uploads.all_done(recycle);
    CHECK(freed == 2);
}

TEST_CASE("Device loss: an upload releases only handles not handed to their owners") {
    for (const bool lost : {false, true}) {
        BuildDevice device;
        int targets = 0, staging = 0;
        const bool built = render::build_for_device(device, "upload", [&] {
            render::UploadGuard target([&] { ++targets; });
            render::UploadGuard first([&] { ++staging; });
            first.hand_off(); // the first piece now belongs to the upload queue
            render::UploadGuard second([&] { ++staging; });
            render::vk_check(lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS, "flush staging buffer");
            second.hand_off();
            target.hand_off();
        });
        CHECK(built == !lost);
        CHECK(targets == (lost ? 1 : 0));
        CHECK(staging == (lost ? 1 : 0));
    }
}

TEST_CASE("Device loss: descriptor construction reports its stage and preserves unrelated errors") {
    BuildDevice device;
    CHECK_FALSE(render::build_for_device(device, "ActorRenderer", [] {
        render::vk_check(VK_ERROR_DEVICE_LOST, "vkCreateDescriptorPool");
    }));
    CHECK(device.reason.find("ActorRenderer") != std::string::npos);
    CHECK(device.reason.find("vkCreateDescriptorPool") != std::string::npos);
    device = {};
    auto failed = [&] { render::vk_check(VK_ERROR_OUT_OF_HOST_MEMORY, "pipeline"); };
    CHECK_THROWS_AS(render::build_for_device(device, "zone", failed), std::runtime_error);
    CHECK_FALSE(device.device_lost());
    CHECK_FALSE(render::build_for_device(device, "zone", [&] {
        device.note_device_lost("upload");
        failed();
    }));
    CHECK(device.reason == "upload");
}

TEST_CASE("Device loss: a slow scene rebuild lost again still enters safe mode and stops after three losses") {
    for (const bool safe_success : {false, true}) {
        P policy;
        P::Clock::time_point now{};
        int attempts = 0;
        const bool restored = policy.recover([&] { return now; }, [&](DeviceLossAction action) {
            ++attempts;
            CHECK(action == (attempts == 1 ? DeviceLossAction::Recover : DeviceLossAction::RecoverSafe));
            now += P::kWindow + seconds(1);
            BuildDevice replacement;
            return render::build_for_device(replacement, "rebuild", [&] {
                if (attempts == 1) replacement.note_device_lost("upload");
                else if (!safe_success) render::vk_check(VK_ERROR_DEVICE_LOST, "vkCreateDescriptorPool");
            });
        });
        CHECK(attempts == 2);
        CHECK(restored == safe_success);
    }
}

namespace {
VKAPI_ATTR VkResult VKAPI_CALL partial_fault(VkDevice, VkDeviceFaultCountsEXT* counts, VkDeviceFaultInfoEXT* info) {
    CHECK(counts->sType == VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT);
    CHECK(info->sType == VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT);
    CHECK(counts->vendorBinarySize == 0);
    CHECK(info->pVendorBinaryData == nullptr);
    if (!counts->addressInfoCount || !counts->vendorInfoCount) return VK_ERROR_UNKNOWN;
    counts->addressInfoCount = counts->vendorInfoCount = 1;
    std::memcpy(info->description, "Page fault", sizeof("Page fault"));
    info->pAddressInfos[0] = {VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT, 0x1234, 16};
    auto& vendor = info->pVendorInfos[0];
    std::memcpy(vendor.description, "Engine", sizeof("Engine"));
    vendor.vendorFaultCode = 17;
    vendor.vendorFaultData = 2;
    return VK_INCOMPLETE;
}

VKAPI_ATTR VkResult VKAPI_CALL empty_fault(VkDevice, VkDeviceFaultCountsEXT* counts, VkDeviceFaultInfoEXT*) {
    counts->addressInfoCount = counts->vendorInfoCount = 0;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL failed_fault(VkDevice, VkDeviceFaultCountsEXT*, VkDeviceFaultInfoEXT*) {
    return VK_ERROR_UNKNOWN;
}
} // namespace

TEST_CASE("Device loss: bounded Vulkan fault reports preserve details without a binary dump") {
    const auto text = render::device_fault_summary(VK_NULL_HANDLE, partial_fault);
    CHECK(text.find("Page fault") != std::string::npos);
    CHECK(text.find("invalid write at GPU address 0x1234, precision 16") != std::string::npos);
    CHECK(text.find("Engine code 0x11, data 0x2") != std::string::npos);
    CHECK(text.find("truncated") != std::string::npos);
    CHECK(render::device_fault_summary(VK_NULL_HANDLE, empty_fault) == "no details supplied");
    CHECK(render::device_fault_summary(VK_NULL_HANDLE, failed_fault).starts_with("query failed"));
}

TEST_CASE("Device loss: the first loss recovers") {
    P p;
    CHECK(p.on_loss(P::Clock::time_point{} + seconds(100)) == DeviceLossAction::Recover);
}

TEST_CASE("Device loss: a second loss soon after recovers with safe settings, a third gives up") {
    P p;
    const auto t0 = P::Clock::time_point{} + seconds(100);
    CHECK(p.on_loss(t0) == DeviceLossAction::Recover);
    CHECK(p.on_loss(t0 + seconds(20)) == DeviceLossAction::RecoverSafe);
    CHECK(p.on_loss(t0 + seconds(40)) == DeviceLossAction::GiveUp);
}

TEST_CASE("Device loss: losses far apart each recover") {
    P p;
    const auto t0 = P::Clock::time_point{} + seconds(100);
    CHECK(p.on_loss(t0) == DeviceLossAction::Recover);
    CHECK(p.on_loss(t0 + P::kWindow + seconds(1)) == DeviceLossAction::Recover);
    CHECK(p.on_loss(t0 + 2 * P::kWindow + seconds(2)) == DeviceLossAction::Recover);
}

TEST_CASE("Device loss: a quiet spell starts the count again") {
    P p;
    const auto t0 = P::Clock::time_point{} + seconds(100);
    CHECK(p.on_loss(t0) == DeviceLossAction::Recover);
    CHECK(p.on_loss(t0 + seconds(10)) == DeviceLossAction::RecoverSafe);
    CHECK(p.on_loss(t0 + seconds(10) + P::kWindow + seconds(1)) == DeviceLossAction::Recover);
}

TEST_CASE("Device loss: making the device again is tried at once, then each second for 10 seconds") {
    CHECK(P::kRetryInterval == seconds(1));
    CHECK(P::kRetryFor == seconds(10));
    CHECK(P::kTries == 11);
}

TEST_CASE("Device loss: only applying graphics settings on a healthy device skips the random wait") {
    CHECK_FALSE(app::recovery_waits(true, true));
    CHECK(app::recovery_waits(true, false));
    CHECK(app::recovery_waits(false, true));
    CHECK(app::recovery_waits(false, false));
}

TEST_CASE("Device loss: vk_check throws DeviceLost for a lost device only") {
    CHECK_NOTHROW(render::vk_check(VK_SUCCESS, "ok"));
    CHECK_THROWS_AS(render::vk_check(VK_ERROR_DEVICE_LOST, "vkQueueSubmit2"), render::DeviceLost);
    try {
        render::vk_check(VK_ERROR_OUT_OF_DEVICE_MEMORY, "vkAllocateMemory");
        FAIL("vk_check did not throw");
    } catch (const render::DeviceLost&) {
        FAIL("an out-of-memory error was taken for a lost device");
    } catch (const std::runtime_error& e) {
        CHECK(std::string(e.what()).find("vkAllocateMemory") != std::string::npos);
    }
}
