#include "render/depth_tiles.h"

#include <algorithm>
#include <limits>
#include <string_view>

#include "core/env.h"

namespace hailstone::render {
namespace {

// The margins of shaders/zone_visibility.comp's shows(): a pixel round the box, and this much depth.
constexpr float kPixelMargin = 1.0f;
constexpr float kDepthMargin = 0.00001f;
constexpr int kCorners = 8;

} // namespace

HiddenActors hidden_actors_named(const char* value) {
    if (!value) return HiddenActors::On;
    const std::string_view name(value);
    if (name == "0") return HiddenActors::Off;
    if (name == "count") return HiddenActors::Count;
    if (name == "check") return HiddenActors::Check;
    return HiddenActors::On;
}

HiddenActors hidden_actors() {
    static const HiddenActors mode = hidden_actors_named(core::env("HIDDEN_ACTORS"));
    return mode;
}

void DepthTiles::fill(std::uint32_t width, std::uint32_t height, const glm::mat4& view_proj,
                      std::span<const float> tiles) {
    width_ = width;
    height_ = height;
    view_proj_ = view_proj;
    coarse_.clear();
    if (tiles.size() != count(width, height)) {
        fine_.clear();
        return;
    }
    fine_.assign(tiles.begin(), tiles.end());
}

DepthTiles::Area DepthTiles::area(const Box& box) const {
    Area out;
    if (fine_.empty()) return out;
    glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
    for (int i = 0; i < kCorners; ++i) {
        const glm::vec4 h = view_proj_ * glm::vec4(i & 1 ? box.max.x : box.min.x, i & 2 ? box.max.y : box.min.y,
                                                   i & 4 ? box.max.z : box.min.z, 1.0f);
        // Also a w that is not a number.
        if (!(h.w > 0.0f)) return out;
        const glm::vec3 ndc = glm::vec3(h) / h.w;
        lo = glm::min(lo, ndc);
        hi = glm::max(hi, ndc);
    }
    if (hi.x < -1.0f || hi.y < -1.0f || lo.x > 1.0f || lo.y > 1.0f) {
        out.where = Where::Outside;
        return out;
    }
    const glm::vec2 size(static_cast<float>(width_), static_cast<float>(height_));
    // The viewport is upside down: the top of the picture is y 1.
    const glm::vec2 top(lo.x, -hi.y), bottom(hi.x, -lo.y);
    const auto tile = [&](glm::vec2 ndc, float margin) {
        return glm::uvec2(glm::clamp((ndc * 0.5f + 0.5f) * size + margin, glm::vec2(0.0f), size - 1.0f)) / kTile;
    };
    out.where = Where::Inside;
    out.first = tile(top, -kPixelMargin);
    out.last = tile(bottom, kPixelMargin);
    out.nearest = hi.z;
    return out;
}

void DepthTiles::forget(const Box& box) {
    // First: one behind the eye has no area, but is not in the picture either.
    if (!box_in_frustum(frustum_from(view_proj_), box)) return;
    const Area a = area(box);
    if (a.where == Where::Outside) return;
    if (a.where == Where::Unbounded) {
        std::fill(fine_.begin(), fine_.end(), 0.0f);
        return;
    }
    const std::size_t stride = across(width_);
    for (std::size_t y = a.first.y; y <= a.last.y; ++y)
        for (std::size_t x = a.first.x; x <= a.last.x; ++x)
            if (float& depth = fine_[y * stride + x]; !(depth > a.nearest + kDepthMargin)) depth = 0.0f;
}

void DepthTiles::finish() {
    if (fine_.empty()) return;
    const std::uint32_t w = across(width_), h = across(height_);
    const std::size_t stride = across(w);
    coarse_.assign(count(w, h), std::numeric_limits<float>::max());
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            float& cell = coarse_[y / kTile * stride + x / kTile];
            cell = std::min(cell, fine_[std::size_t{y} * w + x]);
        }
}

bool DepthTiles::hides(const Box& box) const {
    if (coarse_.empty()) return false;
    const Area a = area(box);
    // A nearest depth of 1 or more reaches the near plane.
    if (a.where != Where::Inside || !(a.nearest < 1.0f)) return false;
    const float nearest = a.nearest + kDepthMargin;
    const std::size_t stride = across(width_), coarse_stride = across(across(width_));
    const glm::uvec2 first = a.first / kTile, last = a.last / kTile;
    for (std::uint32_t cy = first.y; cy <= last.y; ++cy)
        for (std::uint32_t cx = first.x; cx <= last.x; ++cx) {
            if (coarse_[cy * coarse_stride + cx] > nearest) continue;
            const std::uint32_t y0 = std::max(a.first.y, cy * kTile), y1 = std::min(a.last.y, cy * kTile + kTile - 1);
            const std::uint32_t x0 = std::max(a.first.x, cx * kTile), x1 = std::min(a.last.x, cx * kTile + kTile - 1);
            for (std::uint32_t y = y0; y <= y1; ++y)
                for (std::uint32_t x = x0; x <= x1; ++x)
                    if (!(fine_[y * stride + x] > nearest)) return false;
        }
    return true;
}

StillDepth::Step StillDepth::next(const StillView& view, bool movable, std::uint64_t frame, double seconds,
                                  std::size_t draws) {
    const bool still = !movable && frame == frame_ + 1 && view == view_;
    frame_ = frame;
    if (!still) {
        view_ = view;
        still_since_ = frame;
        drop();
        return Step::None;
    }
    if (holds_) return Step::None;
    if (pending_) return frame >= pending_ + delay_ ? Step::Collect : Step::None;
    if (frame < still_since_ + kStillFrames || draws < kLeastDraws || seconds < captured_at_ + kLeastSeconds)
        return Step::None;
    pending_ = frame;
    captured_at_ = seconds;
    return Step::Capture;
}

void StillDepth::collected(bool good) {
    holds_ = good;
    pending_ = 0;
}

void StillDepth::drop() {
    holds_ = false;
    pending_ = 0;
}

} // namespace hailstone::render
