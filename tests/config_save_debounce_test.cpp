// hailstone.ini written once the Options window's changes stop (app/config_save_debounce.h), not on every frame of a
// slider's drag. The loop that calls it (app/client_app.cpp) is not driven here.

#include <doctest/doctest.h>

#include <chrono>

#include "app/config_save_debounce.h"

using namespace hailstone;
using std::chrono::milliseconds;
using D = app::ConfigSaveDebounce;

TEST_CASE("Config save debounce: nothing to write before a change") {
    D d;
    CHECK_FALSE(d.pending());
    CHECK_FALSE(d.take_due(D::Clock::time_point{} + milliseconds(10000)));
    CHECK_FALSE(d.take_pending());
}

TEST_CASE("Config save debounce: a drag's changes are written once, after they stop") {
    D d;
    const auto t0 = D::Clock::time_point{} + milliseconds(1000);
    // A change every frame for 300 ms: nothing written meanwhile.
    auto last = t0;
    for (int ms = 0; ms <= 300; ms += 16) {
        last = t0 + milliseconds(ms);
        d.mark(last);
        CHECK_FALSE(d.take_due(last));
    }
    CHECK_FALSE(d.take_due(last + D::kDelay - milliseconds(1)));
    CHECK(d.take_due(last + D::kDelay));
    // Once only.
    CHECK_FALSE(d.pending());
    CHECK_FALSE(d.take_due(t0 + milliseconds(5000)));
}

TEST_CASE("Config save debounce: a change that never stops is still written after the longest wait") {
    D d;
    const auto t0 = D::Clock::time_point{} + milliseconds(1000);
    bool written = false;
    for (int ms = 0; ms < 10000 && !written; ms += 16) {
        d.mark(t0 + milliseconds(ms));
        written = d.take_due(t0 + milliseconds(ms));
        if (written) CHECK(milliseconds(ms) >= D::kMaxWait);
    }
    CHECK(written);
}

TEST_CASE("Config save debounce: a write that must happen now takes what waits") {
    D d;
    d.mark(D::Clock::time_point{} + milliseconds(1000));
    CHECK(d.take_pending());
    CHECK_FALSE(d.pending());
    CHECK_FALSE(d.take_pending());
}
