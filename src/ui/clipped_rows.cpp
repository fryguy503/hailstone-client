#include "ui/clipped_rows.h"

#include <algorithm>
#include <cmath>

namespace hailstone::ui {
namespace {

// A drawn row this much taller or shorter than recorded has new content; ImGui rounds the table's bottom up.
constexpr float kHeightTolerance = 1.0f;

} // namespace

void ClippedRows::begin(std::size_t count, float width, float font_size, std::uint64_t revision) {
    if (count != count_ || width != width_ || font_size != font_size_ || revision != revision_) {
        count_ = count;
        width_ = width;
        font_size_ = font_size;
        revision_ = revision;
        forget();
    }
    open_row_.reset();
}

void ClippedRows::forget() {
    height_.assign(count_, -1.0f);
    lead_ = -1.0f;
}

bool ClippedRows::ready() const {
    return lead_ >= 0.0f && std::none_of(height_.begin(), height_.end(), [](float h) { return h < 0.0f; });
}

ClippedRows::Range ClippedRows::visible(float view_top, float view_bottom) const {
    Range range;
    range.end = count_;
    if (!ready()) return range;
    float y = lead_;
    std::size_t row = 0;
    while (row < count_ && y + height_[row] <= view_top) y += height_[row++];
    range.first = row;
    range.before = y - lead_;
    while (row < count_ && y < view_bottom) y += height_[row++];
    range.end = std::max(row, range.first);
    for (; row < count_; ++row) range.after += height_[row];
    return range;
}

void ClippedRows::close(float bottom) {
    if (!open_row_) return;
    const std::size_t row = *open_row_;
    open_row_.reset();
    if (row >= height_.size()) return;
    const float height = bottom - open_top_;
    if (height_[row] >= 0.0f && std::fabs(height_[row] - height) > kHeightTolerance) {
        forget();  // the next frame draws every row again
        return;
    }
    height_[row] = height;
}

void ClippedRows::row_top(std::size_t row, float top) {
    close(top);
    if (row == 0) lead_ = top;
    open_row_ = row;
    open_top_ = top;
}

void ClippedRows::gap_top(float top) { close(top); }

void ClippedRows::end(float bottom) { close(bottom); }

} // namespace hailstone::ui
