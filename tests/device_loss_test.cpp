// Recovery from a lost GPU device (docs/research/device-loss.md): when to give up (app/device_loss.h), and that
// vk_check tells a lost device from other failures. The recovery itself (ClientApp::recover_device) needs a GPU and is
// not driven here.

#include <doctest/doctest.h>

#include <chrono>
#include <stdexcept>
#include <string>

#include "app/device_loss.h"
#include "render/vk_util.h"

using namespace hailstone;
using std::chrono::seconds;
using P = app::DeviceLossPolicy;
using app::DeviceLossAction;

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
