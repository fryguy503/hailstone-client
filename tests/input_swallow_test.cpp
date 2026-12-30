// InputSwallow (platform/input_swallow.h): input swallowed while a screen of its own covers the window.

#include <doctest/doctest.h>

#include <cstdint>

#include "platform/input_swallow.h"

using hailstone::platform::InputSwallow;

namespace {

constexpr std::uint32_t kKeyA = 1;
constexpr std::uint32_t kKeyB = 2;
constexpr std::uint32_t kUntrackedKey = 9;

} // namespace

TEST_CASE("InputSwallow: a blocked press is swallowed once and a repeat sets no press") {
    InputSwallow swallow;
    swallow.set_blocked(true);
    CHECK(swallow.active());
    CHECK(swallow.press(kKeyA, false));
    CHECK(swallow.take_press());
    CHECK_FALSE(swallow.take_press());
    CHECK(swallow.press(kKeyA, true));
    CHECK_FALSE(swallow.take_press());
}

TEST_CASE("InputSwallow: a key held while blocked stays swallowed after unblocking") {
    InputSwallow swallow;
    swallow.set_blocked(true);
    REQUIRE(swallow.press(kKeyA, false));
    REQUIRE(swallow.take_press());
    swallow.set_blocked(false);
    CHECK(swallow.active());
    CHECK(swallow.press(kKeyA, true));
    CHECK_FALSE(swallow.press(kKeyB, false));
    CHECK(swallow.release(kKeyA));
    CHECK_FALSE(swallow.active());
    CHECK_FALSE(swallow.release(kKeyA));
}

TEST_CASE("InputSwallow: a release while blocked is swallowed") {
    InputSwallow swallow;
    swallow.set_blocked(true);
    CHECK(swallow.release(kUntrackedKey));
}

TEST_CASE("InputSwallow: release_all forgets held keys and unblocking ends it") {
    InputSwallow swallow;
    swallow.set_blocked(true);
    REQUIRE(swallow.press(kKeyA, true));
    swallow.release_all();
    CHECK(swallow.active()); // still blocked
    swallow.set_blocked(false);
    CHECK_FALSE(swallow.active());
    CHECK_FALSE(swallow.press(kKeyA, true));
    CHECK_FALSE(swallow.release(kKeyA));
}
