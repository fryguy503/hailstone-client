#include <doctest/doctest.h>

#include <vector>

#include "ui/clipped_rows.h"

namespace {

using hailstone::ui::ClippedRows;

// Draws rows of the given heights as a table would: tops from `lead`, each row after the last, the bottom after.
void draw_all(ClippedRows& clip, const std::vector<float>& heights, float lead = 20.0f) {
    float y = lead;
    for (std::size_t i = 0; i < heights.size(); ++i) {
        clip.row_top(i, y);
        y += heights[i];
    }
    clip.end(y);
}

} // namespace

TEST_CASE("Clipped rows draw everything until each row has been measured") {
    ClippedRows clip;
    clip.begin(3, 400.0f, 13.0f, 1);
    CHECK_FALSE(clip.ready());
    const auto all = clip.visible(0.0f, 10.0f);
    CHECK(all.first == 0);
    CHECK(all.end == 3);
    CHECK(all.before == 0.0f);
    CHECK(all.after == 0.0f);
    draw_all(clip, {10.0f, 30.0f, 10.0f});
    CHECK(clip.ready());
}

TEST_CASE("Clipped rows keep the rows in view and give the rest's height") {
    ClippedRows clip;
    const std::vector<float> heights{10.0f, 30.0f, 10.0f, 10.0f, 40.0f, 10.0f};  // tops 20 30 60 70 80 120, end 130
    clip.begin(heights.size(), 400.0f, 13.0f, 1);
    draw_all(clip, heights);
    clip.begin(heights.size(), 400.0f, 13.0f, 1);
    REQUIRE(clip.ready());

    auto range = clip.visible(65.0f, 85.0f);
    CHECK(range.first == 2);
    CHECK(range.end == 5);
    CHECK(range.before == doctest::Approx(40.0f));
    CHECK(range.after == doctest::Approx(10.0f));

    range = clip.visible(-100.0f, 25.0f);  // the top of the list
    CHECK(range.first == 0);
    CHECK(range.end == 1);
    CHECK(range.before == 0.0f);
    CHECK(range.after == doctest::Approx(100.0f));

    range = clip.visible(500.0f, 600.0f);  // scrolled past it
    CHECK(range.first == 6);
    CHECK(range.end == 6);
    CHECK(range.before == doctest::Approx(110.0f));
    CHECK(range.after == 0.0f);
}

TEST_CASE("Clipped rows measure again after the width, the font, the count or the content changes") {
    ClippedRows clip;
    const std::vector<float> heights{10.0f, 10.0f};
    clip.begin(2, 400.0f, 13.0f, 1);
    draw_all(clip, heights);
    clip.begin(2, 400.0f, 13.0f, 1);
    CHECK(clip.ready());
    clip.begin(2, 300.0f, 13.0f, 1);
    CHECK_FALSE(clip.ready());
    draw_all(clip, heights);
    clip.begin(2, 300.0f, 16.0f, 1);
    CHECK_FALSE(clip.ready());
    draw_all(clip, heights);
    clip.begin(2, 300.0f, 16.0f, 2);
    CHECK_FALSE(clip.ready());
    draw_all(clip, heights);
    clip.begin(3, 300.0f, 16.0f, 2);
    CHECK_FALSE(clip.ready());
}

TEST_CASE("Clipped rows measure again when a drawn row's height changes") {
    ClippedRows clip;
    clip.begin(3, 400.0f, 13.0f, 1);
    draw_all(clip, {10.0f, 10.0f, 10.0f});
    // Only the middle row in view; it now wraps to two lines.
    clip.begin(3, 400.0f, 13.0f, 1);
    clip.gap_top(20.0f);
    clip.row_top(1, 30.0f);
    clip.gap_top(50.0f);
    CHECK_FALSE(clip.ready());
    // A spacer's top closes the row before it without measuring the spacer.
    clip.begin(3, 400.0f, 13.0f, 1);
    draw_all(clip, {10.0f, 20.0f, 10.0f});
    clip.begin(3, 400.0f, 13.0f, 1);
    clip.gap_top(20.0f);
    clip.row_top(1, 30.0f);
    clip.gap_top(50.0f);
    CHECK(clip.ready());
    // ImGui rounds the table's bottom up: a fraction of a pixel is the same height.
    clip.begin(3, 400.0f, 13.0f, 1);
    clip.gap_top(20.0f);
    clip.row_top(2, 50.0f);
    clip.end(60.6f);
    CHECK(clip.ready());
}

TEST_CASE("Clipped rows keep the drawn rows' background parity") {
    CHECK(ClippedRows::lead_spacers(0) == 0);
    CHECK(ClippedRows::lead_spacers(1) == 1);
    CHECK(ClippedRows::lead_spacers(2) == 2);
    CHECK(ClippedRows::lead_spacers(7) == 1);
    CHECK(ClippedRows::lead_spacers(8) == 2);
}
