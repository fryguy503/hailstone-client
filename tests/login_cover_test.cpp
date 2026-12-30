// The login cover's timings (app/login_cover.h): the black picture waiting for the login screen's 3D scene, its
// "Loading..." text, its fade-out and the late picture fade over the scene.

#include <doctest/doctest.h>

#include "app/login_cover.h"

using namespace hailstone;

using app::LoginCover;
using app::LoginCoverEnd;
using app::LoginCoverWish;

namespace {

constexpr double kT0 = 0.0;
constexpr double kBeforeTimeout = 1.999;
constexpr double kTimeoutAt = 2.0;
constexpr double kAfterTimeout = 2.1;
constexpr double kFadeDone = 2.2;
constexpr double kBeforeText = 0.999;
constexpr double kTextStart = 1.0;
constexpr double kTextHalf = 1.15;
constexpr double kTextDone = 1.3;
constexpr double kShownAt = 0.5;
constexpr double kShownHalf = 0.6;
constexpr double kShownDone = 0.7;
constexpr double kSkippedAt = 0.3;
constexpr double kSkippedHalf = 0.4;
constexpr double kLateBefore = 1.0;
constexpr double kLateStart = 3.0;
constexpr double kLateHalf = 3.2;
constexpr double kLateDone = 3.4;
constexpr double kNeverPresentedNow = 100.0;

LoginCoverWish normal_wish() {
    LoginCoverWish w;
    w.normal_start = true;
    w.option_on = true;
    w.has_look = true;
    w.area = true;
    return w;
}

} // namespace

TEST_CASE("login cover: before start it holds nothing and shows nothing") {
    LoginCover cover;
    CHECK_FALSE(cover.holding());
    CHECK(cover.end() == LoginCoverEnd::None);
    CHECK(cover.cover_alpha(kT0) == doctest::Approx(0.0));
    CHECK(cover.text_alpha(kT0) == doctest::Approx(0.0));
    CHECK(cover.picture_alpha(true, kT0) == doctest::Approx(0.0));
    CHECK_FALSE(cover.presented(kT0));
}

TEST_CASE("login cover: without a presented frame the wait never times out and shows no text") {
    LoginCover cover;
    cover.start();
    cover.update(normal_wish(), kNeverPresentedNow);
    CHECK(cover.holding());
    CHECK(cover.end() == LoginCoverEnd::None);
    CHECK(cover.cover_alpha(kNeverPresentedNow) == doctest::Approx(1.0));
    CHECK(cover.text_alpha(kNeverPresentedNow) == doctest::Approx(0.0));
}

TEST_CASE("login cover: times out 2 s after the first presented frame and fades out") {
    LoginCover cover;
    cover.start();
    REQUIRE(cover.presented(kT0));
    CHECK_FALSE(cover.presented(kT0));
    cover.update(normal_wish(), kBeforeTimeout);
    CHECK(cover.holding());
    cover.update(normal_wish(), kTimeoutAt);
    CHECK_FALSE(cover.holding());
    CHECK(cover.end() == LoginCoverEnd::Timeout);
    CHECK(cover.cover_alpha(kTimeoutAt) == doctest::Approx(1.0));
    CHECK(cover.cover_alpha(kAfterTimeout) == doctest::Approx(0.5));
    CHECK(cover.cover_alpha(kFadeDone) == doctest::Approx(0.0));
    // An update after the end changes nothing.
    LoginCoverWish later = normal_wish();
    later.scene_shown = true;
    cover.update(later, kAfterTimeout);
    CHECK(cover.end() == LoginCoverEnd::Timeout);
}

TEST_CASE("login cover: Loading... fades in after 1 s and fades with the cover") {
    LoginCover cover;
    cover.start();
    REQUIRE(cover.presented(kT0));
    cover.update(normal_wish(), kBeforeTimeout);
    REQUIRE(cover.holding());
    CHECK(cover.text_alpha(kBeforeText) == doctest::Approx(0.0));
    CHECK(cover.text_alpha(kTextStart) == doctest::Approx(0.0));
    CHECK(cover.text_alpha(kTextHalf) == doctest::Approx(0.5));
    CHECK(cover.text_alpha(kTextDone) == doctest::Approx(1.0));
    cover.update(normal_wish(), kTimeoutAt);
    REQUIRE(cover.end() == LoginCoverEnd::Timeout);
    CHECK(cover.text_alpha(kAfterTimeout) == doctest::Approx(0.5));
}

TEST_CASE("login cover: the scene shown ends the cover with a fade and no late picture fade") {
    LoginCover cover;
    cover.start();
    REQUIRE(cover.presented(kT0));
    LoginCoverWish wish = normal_wish();
    wish.scene_shown = true;
    cover.update(wish, kShownAt);
    CHECK_FALSE(cover.holding());
    CHECK(cover.end() == LoginCoverEnd::SceneShown);
    CHECK(cover.cover_alpha(kShownAt) == doctest::Approx(1.0));
    CHECK(cover.cover_alpha(kShownHalf) == doctest::Approx(0.5));
    CHECK(cover.cover_alpha(kShownDone) == doctest::Approx(0.0));
    CHECK(cover.picture_alpha(true, kShownAt) == doctest::Approx(0.0));

    // At the timeout with the scene shown, the scene wins.
    LoginCover at_timeout;
    at_timeout.start();
    REQUIRE(at_timeout.presented(kT0));
    at_timeout.update(wish, kTimeoutAt);
    CHECK(at_timeout.end() == LoginCoverEnd::SceneShown);
}

TEST_CASE("login cover: a normal start without a free area for the scene does not wait at all") {
    LoginCover without_area;
    without_area.start();
    LoginCoverWish no_room = normal_wish();
    no_room.area = false;
    without_area.update(no_room, 0.0);
    CHECK_FALSE(without_area.holding());
    CHECK(without_area.end() == LoginCoverEnd::NoRoom);
    CHECK_FALSE(without_area.presented(0.0));
    CHECK(without_area.cover_alpha(0.0) == doctest::Approx(0.0));
    CHECK(without_area.text_alpha(0.0) == doctest::Approx(0.0));

    // A free area that appears later does not start the cover: no second black picture.
    no_room.area = true;
    without_area.update(no_room, kShownAt);
    CHECK_FALSE(without_area.holding());
    CHECK(without_area.end() == LoginCoverEnd::NoRoom);
    CHECK(without_area.cover_alpha(kShownAt) == doctest::Approx(0.0));

    // With a free area it waits as usual: still holding at 0 s, before and after the first presented frame.
    LoginCover with_area;
    with_area.start();
    with_area.update(normal_wish(), kT0);
    CHECK(with_area.holding());
    CHECK(with_area.end() == LoginCoverEnd::None);
    REQUIRE(with_area.presented(kT0));
    with_area.update(normal_wish(), kT0);
    CHECK(with_area.holding());
    CHECK(with_area.cover_alpha(kT0) == doctest::Approx(1.0));
}

TEST_CASE("login cover: a free area that goes away while waiting ends the cover at once") {
    LoginCover cover;
    cover.start();
    REQUIRE(cover.presented(kT0));
    cover.update(normal_wish(), 0.1);
    REQUIRE(cover.holding());
    LoginCoverWish no_room = normal_wish();
    no_room.area = false;
    cover.update(no_room, kSkippedAt);
    CHECK_FALSE(cover.holding());
    CHECK(cover.end() == LoginCoverEnd::NoRoom);
    CHECK(cover.cover_alpha(kSkippedAt) == doctest::Approx(0.0));
    CHECK(cover.picture_alpha(true, kLateBefore) == doctest::Approx(0.0));
    // It does not come back if the area returns.
    cover.update(normal_wish(), kShownHalf);
    CHECK_FALSE(cover.holding());
    CHECK(cover.end() == LoginCoverEnd::NoRoom);
}

TEST_CASE("login cover: a failed scene or a lost device ends it at once") {
    {
        LoginCover cover;
        cover.start();
        REQUIRE(cover.presented(kT0));
        LoginCoverWish wish = normal_wish();
        wish.scene_failed = true;
        cover.update(wish, kShownAt);
        CHECK_FALSE(cover.holding());
        CHECK(cover.end() == LoginCoverEnd::SceneFailed);
        CHECK(cover.cover_alpha(kShownAt) == doctest::Approx(0.0));
        LoginCoverWish later = normal_wish();
        later.scene_shown = true;
        cover.update(later, kShownDone);
        CHECK(cover.end() == LoginCoverEnd::SceneFailed);
    }
    {
        LoginCover cover;
        cover.start();
        REQUIRE(cover.presented(kT0));
        LoginCoverWish wish = normal_wish();
        wish.device_lost = true;
        cover.update(wish, kShownAt);
        CHECK_FALSE(cover.holding());
        CHECK(cover.end() == LoginCoverEnd::DeviceLost);
        CHECK(cover.cover_alpha(kShownAt) == doctest::Approx(0.0));
    }
}

TEST_CASE("login cover: not a normal start, option off, no saved look or setup ends it at once") {
    const auto not_wanted = [](auto change) {
        LoginCover cover;
        cover.start();
        REQUIRE(cover.presented(kT0));
        LoginCoverWish wish = normal_wish();
        change(wish);
        cover.update(wish, kShownAt);
        CHECK_FALSE(cover.holding());
        CHECK(cover.end() == LoginCoverEnd::NotWanted);
        CHECK(cover.cover_alpha(kShownAt) == doctest::Approx(0.0));
    };
    not_wanted([](LoginCoverWish& w) { w.normal_start = false; });
    not_wanted([](LoginCoverWish& w) { w.option_on = false; });
    not_wanted([](LoginCoverWish& w) { w.has_look = false; });
    not_wanted([](LoginCoverWish& w) { w.setup = true; });
}

TEST_CASE("login cover: leaving the login screen or a lost device while holding ends it at once") {
    for (const LoginCoverEnd why : {LoginCoverEnd::LeftLogin, LoginCoverEnd::DeviceLost}) {
        CAPTURE(static_cast<int>(why));
        LoginCover cover;
        cover.start();
        REQUIRE(cover.presented(kT0));
        cover.stop(why);
        CHECK_FALSE(cover.holding());
        CHECK(cover.end() == why);
        CHECK(cover.cover_alpha(kT0) == doctest::Approx(0.0));
    }
}

TEST_CASE("login cover: a skipped wait fades the cover out and fades the picture in over the scene") {
    LoginCover cover;
    cover.start();
    REQUIRE(cover.presented(kT0));
    LoginCoverWish wish = normal_wish();
    wish.skipped = true;
    cover.update(wish, kSkippedAt);
    CHECK_FALSE(cover.holding());
    CHECK(cover.end() == LoginCoverEnd::Skipped);
    CHECK(cover.cover_alpha(kSkippedHalf) == doctest::Approx(0.5));
    CHECK(cover.picture_alpha(false, kLateBefore) == doctest::Approx(0.0));
    CHECK(cover.picture_alpha(true, kLateStart) == doctest::Approx(1.0));
    CHECK(cover.picture_alpha(true, kLateHalf) == doctest::Approx(0.5));
    CHECK(cover.picture_alpha(true, kLateDone) == doctest::Approx(0.0));
}

TEST_CASE("login cover: a timeout also fades the picture in over the scene, until stop clears it") {
    LoginCover cover;
    cover.start();
    REQUIRE(cover.presented(kT0));
    cover.update(normal_wish(), kTimeoutAt);
    REQUIRE(cover.end() == LoginCoverEnd::Timeout);
    CHECK(cover.picture_alpha(false, kAfterTimeout) == doctest::Approx(0.0));
    CHECK(cover.picture_alpha(true, kLateStart) == doctest::Approx(1.0));
    CHECK(cover.picture_alpha(true, kLateHalf) == doctest::Approx(0.5));
    CHECK(cover.picture_alpha(true, kLateDone) == doctest::Approx(0.0));

    LoginCover stopped;
    stopped.start();
    REQUIRE(stopped.presented(kT0));
    stopped.update(normal_wish(), kTimeoutAt);
    REQUIRE(stopped.end() == LoginCoverEnd::Timeout);
    stopped.stop(LoginCoverEnd::LeftLogin);
    CHECK(stopped.picture_alpha(true, kLateStart) == doctest::Approx(0.0));
    CHECK(stopped.cover_alpha(kTimeoutAt) == doctest::Approx(0.0));
}

TEST_CASE("login cover: skipped before any frame was presented shows nothing") {
    LoginCover cover;
    cover.start();
    LoginCoverWish wish = normal_wish();
    wish.skipped = true;
    cover.update(wish, kSkippedAt);
    CHECK_FALSE(cover.holding());
    CHECK(cover.end() == LoginCoverEnd::Skipped);
    CHECK(cover.cover_alpha(kSkippedHalf) == doctest::Approx(0.0));
}

TEST_CASE("login cover start: only a normal start with the option, a saved look and no setup") {
    CHECK(app::login_cover_start(true, true, true, false));
    CHECK_FALSE(app::login_cover_start(false, true, true, false));
    CHECK_FALSE(app::login_cover_start(true, false, true, false));
    CHECK_FALSE(app::login_cover_start(true, true, false, false));
    CHECK_FALSE(app::login_cover_start(true, true, true, true));
}

TEST_CASE("login scene complete: the scene is shown and the interface was painted with it") {
    CHECK_FALSE(app::login_scene_complete(false, false));
    CHECK_FALSE(app::login_scene_complete(true, false));
    CHECK_FALSE(app::login_scene_complete(false, true));
    CHECK(app::login_scene_complete(true, true));
}
