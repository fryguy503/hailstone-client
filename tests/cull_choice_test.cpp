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

TEST_CASE("cull choice: Umbral's figures turn it on with one pass") {
    constexpr std::size_t chunks = 40803;
    constexpr CullLoad load{1157371, kPixels};
    CullChoice choice;
    CHECK(choice.next(load, chunks, 1, std::nullopt, 10, 1.0));
    CHECK(choice.next(load, chunks, 1, CullResult{10, load.triangles, 269868}, 13, 1.02));
    CHECK(choice.event() == CullChoice::Event::On);
}

TEST_CASE("cull choice: the Bazaar's few triangles never start a try") {
    Run run;
    for (int i = 0; i < 600; ++i) CHECK_FALSE(run.step({56000, kPixels}, 1000, 2));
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

TEST_CASE("cull choice: a steady load between stop and start keeps it on") {
    // 1.6 times the cost hidden: under the start's 2, over the stop's 1.25.
    const auto cost = static_cast<std::uint64_t>(render::cull_cost(kPixels, kChunks));
    const std::uint64_t between = kLive.triangles - cost * 16 / 10;
    Run run;
    for (int i = 0; i < 10; ++i) run.step(kLive, kLiveKept);
    REQUIRE(run.gpu);
    for (int i = 0; i < 600; ++i) CHECK(run.step(kLive, between));
}

TEST_CASE("cull choice: only a zone that could ever pay gets the buffers") {
    CHECK(render::cull_can_pay(14196787, kChunks));
    CHECK_FALSE(render::cull_can_pay(100000, kChunks));
}

TEST_CASE("cull choice: the second round counts the pre-pass's saving and its own cost") {
    constexpr std::size_t chunks = 1000;
    const CullLoad load{100000, 1000000};
    // 40,000 hidden: too few for the colour pass alone, enough with what the pre-pass saves too.
    const CullResult result{10, load.triangles, 60000};
    CullChoice one;
    REQUIRE(one.next(load, chunks, 1, std::nullopt, 10, 1.0));
    CHECK_FALSE(one.next(load, chunks, 1, result, 13, 1.02));
    CullChoice two;
    REQUIRE(two.next(load, chunks, 1, std::nullopt, 10, 1.0, true));
    CHECK(two.next(load, chunks, 1, result, 13, 1.02, true));
    // 33,000 hidden: the second round's own cost keeps it off.
    CullChoice three;
    REQUIRE(three.next(load, chunks, 1, std::nullopt, 10, 1.0, true));
    CHECK_FALSE(three.next(load, chunks, 1, CullResult{10, load.triangles, 67000}, 13, 1.02, true));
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
