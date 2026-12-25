// render/cull_choice.h: the Adaptive culling setting's choice, from triangle counts.
#include <doctest/doctest.h>

#include <cstdint>
#include <optional>

#include "render/cull_choice.h"

using namespace hailstone;
using render::CullChoice;
using render::CullLoad;
using render::CullResult;

namespace {

constexpr std::uint64_t kPixels = 3840ull * 2053;
constexpr std::size_t kChunks = 22502;
constexpr CullLoad kLive{3286341, kPixels};
constexpr std::uint64_t kLiveKept = 548418;

// Frames at 144 a second. A selection's result arrives three frames after it was made, as in the renderer.
struct Run {
    CullChoice choice;
    std::uint64_t frame = 0;
    bool gpu = false;
    std::optional<CullResult> made[3], result;

    bool step(CullLoad load, std::uint64_t kept, unsigned passes = 1) {
        ++frame;
        gpu = choice.next(load, kChunks, passes, result, frame, static_cast<double>(frame) / 144.0);
        auto& slot = made[frame % 3];
        if (gpu) {
            if (slot) result = slot;
            slot = CullResult{frame, load.triangles, kept};
        }
        return gpu;
    }
    // Frames until the next try starts, at most `limit`.
    int wait_for_try(CullLoad load, std::uint64_t kept, int limit = 1000) {
        for (int i = 1; i <= limit; ++i)
            if (step(load, kept)) return i;
        return -1;
    }
    // Steps a try that fails to its end.
    void finish_try(CullLoad load, std::uint64_t kept) {
        while (step(load, kept)) REQUIRE(choice.event() == CullChoice::Event::None);
    }
};

} // namespace

TEST_CASE("cull choice: the live view's figures turn it on, with one pass and with two") {
    for (unsigned passes : {1u, 2u}) {
        CullChoice choice;
        CHECK(choice.next(kLive, kChunks, passes, std::nullopt, 10, 1.0));
        const CullResult result{10, kLive.triangles, kLiveKept};
        CHECK(choice.next(kLive, kChunks, passes, result, 13, 1.02));
        CHECK(choice.event() == CullChoice::Event::On);
        CHECK(choice.judged().kept == kLiveKept);
    }
}

TEST_CASE("cull choice: Umbral's measured figures turn it on with one pass and two rounds") {
    constexpr std::size_t chunks = 40793;
    constexpr CullLoad load{516176, kPixels};
    CullChoice choice;
    REQUIRE(choice.next(load, chunks, 1, std::nullopt, 10, 1.0, true));
    CHECK(choice.next(load, chunks, 1, CullResult{10, 516176, 192441}, 13, 1.02, true));
    CHECK(choice.event() == CullChoice::Event::On);
}

TEST_CASE("cull choice: the measured views pick the faster way") {
    struct View {
        const char* name;
        CullLoad load;
        std::size_t chunks;
        unsigned passes;
        std::uint64_t sent, kept;
        bool on;
    };
    constexpr View views[] = {
        {"live", {1517265, kPixels}, 22484, 2, 1517265, 495451, true},
        {"entry", {2269534, kPixels}, 22484, 2, 2269534, 509330, true},
        {"forest", {2458693, kPixels}, 22484, 1, 2458693, 584435, true},
        {"long", {1463602, kPixels}, 22484, 1, 1463602, 1224319, false},
        {"umbral", {516176, kPixels}, 40793, 1, 516176, 192441, true},
        {"live turn", {1512746, kPixels}, 22484, 2, 1512746, 500445, true},
        {"umbral turn", {509326, kPixels}, 40793, 1, 509326, 193088, true},
    };
    for (const View& v : views) {
        CAPTURE(v.name);
        CullChoice choice;
        REQUIRE(choice.next(v.load, v.chunks, v.passes, std::nullopt, 10, 1.0, true));
        const bool on = choice.next(v.load, v.chunks, v.passes, CullResult{10, v.sent, v.kept}, 13, 1.02, true);
        CHECK(on == v.on);
        CHECK(choice.event() == (v.on ? CullChoice::Event::On : CullChoice::Event::Failed));
    }
    // The Bazaar, empty and with 40 characters alike: too few triangles ever pay, so it never tries.
    CullChoice bazaar;
    for (std::uint64_t frame = 1; frame <= 600; ++frame)
        CHECK_FALSE(bazaar.next({56032, kPixels}, 5988, 2, std::nullopt, frame, static_cast<double>(frame) / 144.0,
                                true));
}

TEST_CASE("cull choice: a failed try waits 2 s, or 0.25 s after a larger load") {
    Run run;
    REQUIRE(run.step(kLive, kLive.triangles));
    run.finish_try(kLive, kLive.triangles);
    CHECK(run.choice.event() == CullChoice::Event::Failed);
    const int same = run.wait_for_try(kLive, kLive.triangles);
    CHECK(same >= 287); // 2 s at 144 frames a second
    CHECK(same <= 289);
    run.finish_try(kLive, kLive.triangles);
    const CullLoad grown{kLive.triangles * 13 / 10, kPixels};
    const int sooner = run.wait_for_try(grown, grown.triangles);
    CHECK(sooner >= 35);
    CHECK(sooner <= 37);
}

TEST_CASE("cull choice: a result from before the try is ignored") {
    CullChoice choice;
    REQUIRE(choice.next(kLive, kChunks, 1, std::nullopt, 100, 1.0));
    const CullResult old{50, kLive.triangles, 0};
    CHECK(choice.next(kLive, kChunks, 1, old, 101, 1.01));
    CHECK(choice.event() == CullChoice::Event::None);
}

TEST_CASE("cull choice: a try without a result ends") {
    CullChoice choice;
    REQUIRE(choice.next(kLive, kChunks, 1, std::nullopt, 100, 1.0));
    for (std::uint64_t frame = 101; frame < 108; ++frame)
        CHECK(choice.next(kLive, kChunks, 1, std::nullopt, frame, 1.0));
    CHECK_FALSE(choice.next(kLive, kChunks, 1, std::nullopt, 108, 1.0));
    CHECK(choice.event() == CullChoice::Event::Failed);
}

TEST_CASE("cull choice: on stays on for 29 poor results and stops at 30") {
    CullChoice choice;
    REQUIRE(choice.next(kLive, kChunks, 1, std::nullopt, 1, 0.0));
    REQUIRE(choice.next(kLive, kChunks, 1, CullResult{1, kLive.triangles, kLiveKept}, 4, 0.0));
    std::uint64_t frame = 5, asked = 8; // each call a frame of its own
    const auto poor = [&] {
        const CullResult result{frame, kLive.triangles, kLive.triangles - 1000};
        const bool on = choice.next(kLive, kChunks, 1, result, asked++, 1.0);
        ++frame;
        return on;
    };
    for (int i = 0; i < 29; ++i) CHECK(poor());
    // The same result twice counts once.
    CHECK(choice.next(kLive, kChunks, 1, CullResult{frame - 1, kLive.triangles, kLive.triangles}, asked++, 1.0));
    CHECK_FALSE(poor());
    CHECK(choice.event() == CullChoice::Event::Off);
}

TEST_CASE("cull choice: on stops after 30 results under the hidden share even with the saving above the floor") {
    CullChoice choice;
    REQUIRE(choice.next(kLive, kChunks, 1, std::nullopt, 1, 0.0));
    REQUIRE(choice.next(kLive, kChunks, 1, CullResult{1, kLive.triangles, kLiveKept}, 4, 0.0));
    // 35% hidden: 1,150,219 hidden is above the cost floor, under the 40% stop share.
    const std::uint64_t kept = kLive.triangles * 65 / 100;
    std::uint64_t frame = 5, asked = 8;
    const auto poor = [&] {
        const CullResult result{frame, kLive.triangles, kept};
        const bool on = choice.next(kLive, kChunks, 1, result, asked++, 1.0);
        ++frame;
        return on;
    };
    for (int i = 0; i < 29; ++i) CHECK(poor());
    CHECK_FALSE(poor());
    CHECK(choice.event() == CullChoice::Event::Off);
}

TEST_CASE("cull choice: hidden triangles under the cost floor fail a try and stop one") {
    CullChoice failed;
    REQUIRE(failed.next(kLive, kChunks, 1, std::nullopt, 10, 1.0));
    // 60% hidden of 300,000 passes the share, but 180,000 is under 0.75 of the 272,415 cost.
    CHECK_FALSE(failed.next(kLive, kChunks, 1, CullResult{10, 300000, 120000}, 13, 1.02));
    CHECK(failed.event() == CullChoice::Event::Failed);
    CullChoice on;
    REQUIRE(on.next(kLive, kChunks, 1, std::nullopt, 1, 0.0));
    REQUIRE(on.next(kLive, kChunks, 1, CullResult{1, kLive.triangles, kLiveKept}, 4, 0.0));
    std::uint64_t frame = 5, asked = 8;
    const auto under = [&] {
        const CullResult result{frame, 300000, 120000};
        const bool still = on.next(kLive, kChunks, 1, result, asked++, 1.0);
        ++frame;
        return still;
    };
    for (int i = 0; i < 29; ++i) CHECK(under());
    CHECK_FALSE(under());
    CHECK(on.event() == CullChoice::Event::Off);
}

TEST_CASE("cull choice: a try under the start share fails even when the saving is well above the floor") {
    CullChoice choice;
    REQUIRE(choice.next(kLive, kChunks, 1, std::nullopt, 10, 1.0));
    // 45% hidden: 1,478,853 hidden is well above the cost floor, under the 50% start share.
    CHECK_FALSE(choice.next(kLive, kChunks, 1, CullResult{10, kLive.triangles, kLive.triangles * 55 / 100}, 13, 1.02));
    CHECK(choice.event() == CullChoice::Event::Failed);
}

TEST_CASE("cull choice: a steady load between the shares that stop and start it keeps it on") {
    // 45% hidden: under the start's 50%, over the stop's 40%, and more than the cost floor.
    const std::uint64_t between = kLive.triangles * 45 / 100;
    Run run;
    for (int i = 0; i < 10; ++i) run.step(kLive, kLiveKept);
    REQUIRE(run.gpu);
    for (int i = 0; i < 600; ++i) CHECK(run.step(kLive, kLive.triangles - between));
}

TEST_CASE("cull choice: only a zone that could ever pay gets the buffers") {
    CHECK(render::cull_can_pay(14196787, kChunks));
    CHECK_FALSE(render::cull_can_pay(100000, kChunks));
}

TEST_CASE("cull choice: the second round's pre-pass saving lets a try start and its cost raises the floor") {
    constexpr std::size_t chunks = 1000;
    const CullLoad load{30000, 1000000};
    // One pass: 30,000 is under 1.5 times the 23,800 cost, so no try.
    CullChoice one;
    CHECK_FALSE(one.next(load, chunks, 1, std::nullopt, 10, 1.0));
    // Two rounds: 30,000 x 1.6 reaches 1.5 times the 26,900 cost, and 60% hidden weighs more than its floor.
    CullChoice two;
    REQUIRE(two.next(load, chunks, 1, std::nullopt, 10, 1.0, true));
    CHECK(two.next(load, chunks, 1, CullResult{10, load.triangles, 12000}, 13, 1.02, true));
    CHECK(two.event() == CullChoice::Event::On);
    // Its own late cost raises the floor: 12,000 x 1.6 = 19,200 is under 0.75 x 26,900 = 20,175 (17,850 without it).
    CullChoice floor;
    REQUIRE(floor.next(load, chunks, 1, std::nullopt, 10, 1.0, true));
    CHECK_FALSE(floor.next(load, chunks, 1, CullResult{10, 22000, 10000}, 13, 1.02, true));
    CHECK(floor.event() == CullChoice::Event::Failed);
}

TEST_CASE("cull choice: asked twice in a frame it answers the same and moves once") {
    CullChoice choice;
    REQUIRE(choice.next(kLive, kChunks, 1, std::nullopt, 100, 1.0));
    // The same frame again: a result that would end the try is not looked at.
    const CullResult poor{100, kLive.triangles, kLive.triangles};
    CHECK(choice.next(kLive, kChunks, 1, poor, 100, 1.0));
    CHECK(choice.event() == CullChoice::Event::None);
    CHECK_FALSE(choice.next(kLive, kChunks, 1, poor, 101, 1.01));
    CHECK_FALSE(choice.next(kLive, kChunks, 1, poor, 101, 1.01));
    CHECK(choice.event() == CullChoice::Event::None);
}
