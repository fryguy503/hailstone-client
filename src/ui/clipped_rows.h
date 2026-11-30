#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace hailstone::ui {

// Clipping for a list whose rows differ in height (wrapped text), which ImGuiListClipper (one height for all) cannot
// place. One frame draws every row and records where each starts; later frames draw only the rows in view and stand
// one spacer in for the rest, until the width, the font, the row count or the content revision changes, or a drawn
// row turns out to have a new height. Positions are measured from the list's top (the cursor before its table).
class ClippedRows {
public:
    struct Range {
        std::size_t first = 0;  // the first row to draw
        std::size_t end = 0;    // one past the last
        float before = 0.0f;    // the height the rows before `first` take
        float after = 0.0f;     // the height the rows from `end` take
    };

    // Starts a frame. A change of any argument since the last frame forgets the heights.
    void begin(std::size_t count, float width, float font_size, std::uint64_t revision);
    // True when every row's place is known, so rows out of view may be skipped.
    bool ready() const;
    // The rows that overlap [view_top, view_bottom]; every row, without spacers, until ready().
    Range visible(float view_top, float view_bottom) const;

    // The top of a drawn row.
    void row_top(std::size_t row, float top);
    // The top of a spacer: it ends the row drawn before it.
    void gap_top(float top);
    // The list's bottom, after its table: it ends the last drawn row.
    void end(float bottom);

    // How many table rows stand in for the rows before `first`: as many as keep the drawn rows' alternating
    // background on the same parity as when every row is drawn (an odd number of rows hidden takes one, an even two).
    static std::size_t lead_spacers(std::size_t first) { return first == 0 ? 0 : (first % 2 == 1 ? 1 : 2); }

private:
    void close(float bottom);
    void forget();

    std::size_t count_ = 0;
    float width_ = -1.0f;
    float font_size_ = -1.0f;
    std::uint64_t revision_ = 0;
    std::vector<float> height_;  // per row; negative while unknown
    float lead_ = -1.0f;         // the first row's top
    std::optional<std::size_t> open_row_;
    float open_top_ = 0.0f;
};

} // namespace hailstone::ui
