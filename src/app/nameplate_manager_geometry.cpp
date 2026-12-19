// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Fryguy
#include "app/nameplate_manager_detail.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <span>
#include <utility>

namespace hailstone::app::nameplates::detail {
namespace {

constexpr std::size_t max_badges = 8;

struct Point { float x, y; };
struct TextMetric { float width, height, x0, y0, x1, y1; };
struct Ink { float left, top, right, bottom; };
struct BadgeLayout {
    const Badge* data;
    float width, font, icon_width;
    float x = 0, y = 0;
};

std::uint32_t tone(std::uint32_t rgb, float factor)
{
    std::uint32_t result = 0;
    for (const unsigned shift : {0u, 8u, 16u}) {
        const auto channel = static_cast<unsigned>(std::min(255.0f,
            std::floor(static_cast<float>((rgb >> shift) & 255u) * factor + 0.5f)));
        result |= channel << shift;
    }
    return result;
}

float clamped(float value, float low, float high, float fallback)
{
    return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
}

class Geometry {
public:
    Geometry(const PlateStyle& style, const game::NameplateCanvasFrame& frame, const game::NameplateCanvasCandidate& actor,
             const game::NameplateCanvasRegistry& registry, FrameDrawing& drawing)
        : style_(style), registry_(registry), drawing_(drawing), font_(frame.font), corpse_(actor.spawn.corpse),
          name_(drawing.plate_name)
    {
        plate_.first_command = drawing.commands().size();
        unit_ = std::clamp(style.scale * clamped(actor.native_scale, 0.1f, 4.0f, 1), 0.1f, 4.0f);
        fs_ = std::clamp(clamped(frame.font_size, 4, 256, 14) * unit_ *
                         clamped(style.font_scale, 0.5f, 2, 1), 4.0f, 256.0f);
        const auto tag_scale = style.layout == "classic_health" ?
            clamped(actor.standard_tag_scale, 0.5f, 1, 1) : 0.8f;
        tag_font_ = std::max(4.0f, fs_ * tag_scale);
        bar_font_ = std::max(4.0f, fs_ * 0.72f);
        width_ = std::clamp(style.width, 24.0f, 600.0f) * unit_;
        gap_ = 2 * unit_;
        if (style.frame_style == "runic") ornament_ = 4 * unit_;
        else if (style.frame_style == "bevel" || style.frame_style == "glass") ornament_ = 3 * unit_;
        row_gap_ = gap_ + ornament_ * 2;
        target_ = actor.context.target && style.show_marker && style.target_style != "none";
    }

    std::optional<PlateModel> build();

private:
    void set_body_width()
    {
        cast_width_ = style_.cast_width > 0 ? std::clamp(style_.cast_width, 24.0f, 600.0f) * unit_ : width_;
        body_width_ = style_.cast ? std::max(width_, cast_width_) : width_;
        if (target_ && style_.target_style == "chevrons") {
            // Clear the widest bar, including its frame art and stroke fringe.
            const auto bar_width = style_.health || style_.resource || !style_.cast ? body_width_ : cast_width_;
            auto frame_fringe = 1 + ornament_;
            if (style_.frame_style == "runic") frame_fringe = 1 + 15 * unit_;
            else if (style_.frame_style == "glass") frame_fringe += unit_ / 2;
            else if (style_.frame_style == "bevel") frame_fringe += 0.75f * unit_;
            else if (style_.frame_style == "minimal") frame_fringe = 1 + std::max(0.25f, 2 * unit_);
            const auto stroke_fringe = 1 + unit_;
            chevron_tip_ = bar_width / 2 + std::max(5 * unit_, frame_fringe + stroke_fringe + gap_);
            chevron_right_ = chevron_tip_ + 12 * unit_ + stroke_fringe;
        }
    }

    const PlateStyle& style_;
    const game::NameplateCanvasRegistry& registry_;
    FrameDrawing& drawing_;
    int font_;
    bool corpse_;
    float unit_, fs_, tag_font_, bar_font_, width_, gap_, ornament_ = 0, row_gap_, cast_width_, body_width_;
    float chevron_tip_ = 0, chevron_right_ = 0, reserved_ = 0, name_width_ = 0;
    bool target_ = false, failed_ = false, inside_ = false;
    std::string& name_;
    PlateModel plate_;
    static constexpr auto infinity = std::numeric_limits<float>::infinity();
    Ink ink_{infinity, infinity, -infinity, -infinity};

    TextMetric measured(std::string_view text, float size);
    float extent(std::string_view text, float size);
    std::pair<float, float> text_height(std::string_view text, float size);
    std::string_view fit(std::string_view text, float size, float width, std::string_view prefix = {}, std::string_view suffix = {});
    void emit(game::CanvasCommand command, const Ink& ink, std::string_view text = {});
    void rect(float x0, float y0, float x1, float y1, std::uint32_t color,
              float rounding = 0, float thickness = 0, float opacity = 1);
    void line(Point a, Point b, std::uint32_t color, float thickness, float opacity = 1);
    void triangle(Point a, Point b, Point c, std::uint32_t color);
    void circle(Point center, float radius, std::uint32_t color, float thickness = 0);
    void label(std::string_view text, float x, float y, float size, float available, std::string_view align,
               std::uint32_t color, bool shadow, std::size_t prefix = 0, std::uint32_t prefix_color = 0);
    void polygon(std::initializer_list<Point> points, std::uint32_t color, float thickness = 0);
    void diamond(Point center, float radius, std::uint32_t color);
    void vector_icon(std::string_view kind, Point center, float radius, std::uint32_t color);
    bool image_icon(std::uint32_t spell, Point center, float radius);
    void fill(float x0, float y0, float x1, float y1, std::uint32_t color, float rounding);
    void target_trim(float x0, float y0, float x1, float y1, float rounding);
    float warder_badge_width(std::string_view stat, float stat_size);
    float classic_health_width(bool show_name, std::string_view stat, float stat_size);
    void classic_health(float y, float height, bool show_name, std::string_view stat, float stat_size);
    void headline(float y, float height, bool show_name, std::string_view stat, float stat_size);
    void warder_shell(float y, float height, bool show_name, std::string_view stat, float stat_size);
    void rich_headline(float y, float height, bool show_name, std::string_view stat, float stat_size);
    void clock(float y, float height, float width);
    void draw_bar(const std::optional<Bar>&, float y, float height, float width, std::string_view align,
                  bool primary, bool is_health, bool show_text = true, bool rail = false);
};

TextMetric Geometry::measured(std::string_view text, float size)
{
    if (text.empty()) return {0, size, 0, 0, 0, size};
    auto key = std::hash<std::string_view>{}(text);
    key ^= std::hash<std::uint32_t>{}(std::bit_cast<std::uint32_t>(size)) + (key << 6) + (key >> 2);
    auto& entry = drawing_.measurements[key % drawing_.measurements.size()];
    const auto metric = [](const game::CanvasTextMetrics& m) {
        return TextMetric{m.width, m.height, m.ink_x0, m.ink_y0, m.ink_x1, m.ink_y1};
    };
    if (entry.generation == drawing_.generation && entry.size == size && entry.font == font_ && entry.text == text) {
        return metric(entry.bounds);
    }
    const auto m = registry_.measure(text, size, font_);
    if (m && std::isfinite(m->width) && std::isfinite(m->height) && m->width >= 0 && m->width <= 131072 &&
        m->height >= 0 && m->height <= 4096 && std::isfinite(m->ink_x0) && std::isfinite(m->ink_y0) &&
        std::isfinite(m->ink_x1) && std::isfinite(m->ink_y1) && std::abs(m->ink_x0) <= 131072 &&
        std::abs(m->ink_y0) <= 131072 && std::abs(m->ink_x1) <= 131072 && std::abs(m->ink_y1) <= 131072 &&
        m->ink_x1 >= m->ink_x0 && m->ink_y1 >= m->ink_y0) {
        entry.text.assign(text);
        entry.bounds = *m;
        entry.size = size;
        entry.font = font_;
        entry.generation = drawing_.generation;
        return metric(*m);
    }
    failed_ = true;
    return {0, size, 0, 0, 0, size};
}

float Geometry::extent(std::string_view text, float size)
{
    const auto m = measured(text, size);
    return std::max(m.width, m.x1) - std::min(0.0f, m.x0);
}

std::pair<float, float> Geometry::text_height(std::string_view text, float size)
{
    const auto m = measured(text, size);
    const auto top = std::min(0.0f, m.y0);
    return {std::max({size, m.height, m.y1}) - top, top};
}

std::string_view Geometry::fit(std::string_view text, float size, float available, std::string_view prefix, std::string_view suffix)
{
    if (text.empty() || available <= 0) return {};
    // Measuring a badge then subtracting its positioned padding can round the
    // available space down by a few float ULPs.
    constexpr float pixel_tolerance = 0.001f;
    auto& fitted = drawing_.fitted;
    std::string_view full = text;
    if (!prefix.empty() || !suffix.empty()) {
        fitted.assign(prefix).append(text).append(suffix);
        full = fitted;
    }
    if (extent(full, size) <= available + pixel_tolerance) return full;
    fitted.assign(prefix).append("...").append(suffix);
    if (extent(fitted, size) > available + pixel_tolerance) return {};
    auto& offsets = drawing_.clipping_offsets;
    utf8_offsets(text, offsets);
    auto& candidate = drawing_.candidate;
    std::size_t low = 1, high = offsets.size();
    while (low < high) {
        const auto middle = low + (high - low) / 2;
        candidate.assign(prefix).append(text.substr(0, offsets[middle])).append("...").append(suffix);
        if (extent(candidate, size) <= available + pixel_tolerance) {
            fitted.assign(candidate);
            low = middle + 1;
        } else high = middle;
    }
    return fitted;
}

void Geometry::emit(game::CanvasCommand c, const Ink& ink, std::string_view text)
{
    if (c.alpha <= 0) return;
    if (drawing_.commands().size() - plate_.first_command >= game::kCanvasMaxCommands) {
        failed_ = true;
        return;
    }
    plate_.vertex_cost += drawing_.append(std::move(c), text);
    ink_.left = std::min(ink_.left, ink.left);
    ink_.top = std::min(ink_.top, ink.top);
    ink_.right = std::max(ink_.right, ink.right);
    ink_.bottom = std::max(ink_.bottom, ink.bottom);
}

void Geometry::rect(float x0, float y0, float x1, float y1, std::uint32_t color, float rounding, float thickness, float opacity)
{
    if (x1 <= x0 || y1 <= y0) return;
    game::CanvasCommand c{};
    const bool outline = thickness > 0;
    c.kind = outline ? game::CanvasCommandKind::Rect : game::CanvasCommandKind::RectFilled;
    c.color = color;
    c.alpha = style_.alpha * opacity;
    c.x0 = x0; c.y0 = y0; c.x1 = x1; c.y1 = y1;
    c.rounding = rounding;
    if (outline) c.thickness = std::clamp(thickness, 0.01f, 64.0f);
    const auto fringe = 1 + (outline ? c.thickness / 2 : 0);
    emit(c, {x0 - fringe, y0 - fringe, x1 + fringe, y1 + fringe});
}

void Geometry::line(Point a, Point b, std::uint32_t color, float thickness, float opacity)
{
    game::CanvasCommand c{};
    c.kind = game::CanvasCommandKind::Line;
    c.color = color;
    c.alpha = style_.alpha * opacity;
    c.thickness = std::clamp(thickness, 0.01f, 64.0f);
    c.x0 = a.x; c.y0 = a.y; c.x1 = b.x; c.y1 = b.y;
    const auto fringe = 1 + c.thickness / 2;
    emit(c, {std::min(a.x, b.x) - fringe, std::min(a.y, b.y) - fringe,
             std::max(a.x, b.x) + fringe, std::max(a.y, b.y) + fringe});
}

void Geometry::triangle(Point a, Point b, Point c, std::uint32_t color)
{
    game::CanvasCommand command{};
    command.kind = game::CanvasCommandKind::TriangleFilled;
    command.color = color;
    command.alpha = style_.alpha;
    command.x0 = a.x; command.y0 = a.y;
    command.x1 = b.x; command.y1 = b.y;
    command.x2 = c.x; command.y2 = c.y;
    emit(command, {std::min({a.x, b.x, c.x}) - 1, std::min({a.y, b.y, c.y}) - 1,
                   std::max({a.x, b.x, c.x}) + 1, std::max({a.y, b.y, c.y}) + 1});
}

void Geometry::circle(Point center, float radius, std::uint32_t color, float thickness)
{
    game::CanvasCommand c{};
    const bool outline = thickness > 0;
    c.kind = outline ? game::CanvasCommandKind::Circle : game::CanvasCommandKind::CircleFilled;
    c.color = color;
    c.alpha = style_.alpha;
    c.x = center.x; c.y = center.y;
    c.radius = radius;
    c.segments = 32;
    if (outline) c.thickness = std::clamp(thickness, 0.01f, 64.0f);
    const auto outer = radius + 1 + (outline ? c.thickness / 2 : 0);
    emit(c, {center.x - outer, center.y - outer, center.x + outer, center.y + outer});
}

void Geometry::label(std::string_view text, float x, float y, float size, float available, std::string_view align,
                     std::uint32_t color, bool shadow, std::size_t prefix, std::uint32_t prefix_color)
{
    auto fitted = fit(text, size, available);
    if (fitted.empty()) return;
    const auto m = measured(fitted, size);
    const auto width = std::max(m.width, m.x1) - std::min(0.0f, m.x0);
    const auto shift = align == "left" ? 0.0f : align == "right" ? available - width : (available - width) / 2;
    x += shift - std::min(0.0f, m.x0);
    const auto print = [&](std::string_view piece, const TextMetric& ink, float tx, float ty, std::uint32_t rgb, float opacity) {
        game::CanvasCommand c{};
        c.kind = game::CanvasCommandKind::Text;
        c.color = rgb;
        c.alpha = style_.alpha * opacity;
        c.x = tx; c.y = ty;
        c.size = size;
        c.font = font_;
        emit(c, {tx + ink.x0, ty + ink.y0, tx + ink.x1, ty + ink.y1}, piece);
    };
    if (shadow) print(fitted, m, x + unit_, y + unit_, 0, 0.82f);
    if (prefix > 0 && prefix_color != color) {
        if (fitted.size() <= prefix) print(fitted, m, x, y, prefix_color, 1);
        else {
            const std::string_view name(fitted);
            const auto head = name.substr(0, prefix), rest = name.substr(prefix);
            const auto head_metric = measured(head, size);
            print(head, head_metric, x, y, prefix_color, 1);
            print(rest, measured(rest, size), x + head_metric.width, y, color, 1);
        }
    } else print(fitted, m, x, y, color, 1);
}

void Geometry::polygon(std::initializer_list<Point> points, std::uint32_t color, float thickness)
{
    const auto* p = points.begin();
    if (thickness > 0) {
        for (std::size_t i = 0; i < points.size(); ++i) line(p[i], p[(i + 1) % points.size()], color, thickness);
    } else {
        for (std::size_t i = 1; i + 1 < points.size(); ++i) triangle(p[0], p[i], p[i + 1], color);
    }
}

void Geometry::diamond(Point center, float r, std::uint32_t color)
{
    const auto [x, y] = center;
    polygon({{x - r, y}, {x, y - r}, {x + r, y}, {x, y + r}}, color);
}

void Geometry::vector_icon(std::string_view kind, Point center, float r, std::uint32_t color)
{
    const auto stroke = std::max(0.5f, 0.18f * r);
    const auto p = [&](float hx, float hy) -> Point { return {center.x + hx * r, center.y + hy * r}; };
    if (kind == "eye") {
        auto top = p(-1, 0), bottom = top;
        for (int n = 1; n <= 8; ++n) {
            const auto t = static_cast<float>(n) / 8.0f;
            const auto bulge = 2.4f * t * (1 - t);
            const auto next_top = p(2 * t - 1, -bulge), next_bottom = p(2 * t - 1, bulge);
            line(top, next_top, color, stroke);
            line(bottom, next_bottom, color, stroke);
            top = next_top; bottom = next_bottom;
        }
        circle(center, r * 0.3f, color);
    } else if (kind == "peace") {
        triangle(p(0, 0.2f), p(-0.7f, -1), p(0.15f, -0.3f), color);
        triangle(p(-0.3f, 0.3f), p(-1, 0.6f), p(-0.6f, -0.2f), color);
        circle(p(0.15f, 0.1f), r * 0.45f, color);
        circle(p(0.55f, -0.2f), r * 0.25f, color);
        triangle(p(0.7f, -0.3f), p(1, -0.15f), p(0.7f, 0), color);
        line(p(0.6f, 0.15f), p(0.9f, 0.8f), color, stroke);
    } else if (kind == "sleep") {
        line(p(-0.8f, -0.8f), p(0.8f, -0.8f), color, stroke);
        line(p(0.8f, -0.8f), p(-0.8f, 0.8f), color, stroke);
        line(p(-0.8f, 0.8f), p(0.8f, 0.8f), color, stroke);
    } else if (kind == "sword") {
        polygon({p(-0.15f, 0.2f), p(0.75f, -0.85f), p(0.85f, -0.75f), p(0.1f, 0.4f)}, color);
        line(p(-0.65f, 0.75f), p(-0.1f, 0.2f), color, stroke * 2);
        line(p(-0.5f, 0), p(0.4f, 0.7f), color, stroke * 1.5f);
    } else circle(center, r * 0.8f, color, stroke);
}

bool Geometry::image_icon(std::uint32_t spell, Point center, float r)
{
    if (spell > 65535) return false;
    const auto image = registry_.icon(spell);
    if (!image || !image->texture || !std::isfinite(image->u0) || !std::isfinite(image->v0) ||
        !std::isfinite(image->u1) || !std::isfinite(image->v1) || image->u0 < 0 || image->v0 < 0 ||
        image->u1 > 1 || image->v1 > 1 || image->u1 < image->u0 || image->v1 < image->v0) return false;
    game::CanvasCommand c{};
    c.kind = game::CanvasCommandKind::Image;
    c.color = 0xffffff;
    c.alpha = style_.alpha;
    c.texture = image->texture;
    c.u0 = image->u0; c.v0 = image->v0; c.u1 = image->u1; c.v1 = image->v1;
    c.x0 = center.x - r; c.y0 = center.y - r; c.x1 = center.x + r; c.y1 = center.y + r;
    emit(c, {c.x0, c.y0, c.x1, c.y1});
    return true;
}

void Geometry::fill(float x0, float y0, float x1, float y1, std::uint32_t color, float rounding)
{
    if (x1 <= x0 || y1 <= y0) return;
    if (style_.texture == "gradient" || style_.texture == "gloss") {
        game::CanvasCommand c{};
        c.kind = game::CanvasCommandKind::Gradient;
        c.x0 = x0; c.y0 = y0; c.x1 = x1; c.y1 = y1;
        c.alpha = c.alpha2 = style_.alpha;
        c.color = tone(color, 1.15f); c.color2 = tone(color, 0.75f);
        c.rounding = rounding;
        emit(c, {x0 - 1, y0 - 1, x1 + 1, y1 + 1});
    } else rect(x0, y0, x1, y1, color, rounding);
    if (style_.texture == "gloss") {
        const auto shine = (y1 - y0) * 0.42f;
        rect(x0, y0, x1, y0 + shine, 0xffffff, std::min(rounding, shine / 2), 0, 0.23f);
        line({x0, y0 + shine}, {x1, y0 + shine}, 0xffffff, std::min(unit_, y1 - y0), 0.18f);
    }
}

void Geometry::target_trim(float x0, float y0, float x1, float y1, float rounding)
{
    const auto border = style_.border;
    if (style_.target_style == "arrow") {
        rect(x0 - unit_, y0 - unit_, x1 + unit_, y1 + unit_, border, rounding, unit_);
    } else if (style_.target_style == "chevrons") {
        const auto middle = (y0 + y1) / 2;
        for (const auto side : {-1.0f, 1.0f}) {
            for (const auto distance : {0.0f, 7.0f}) {
                const auto tip = side * (chevron_tip_ + distance * unit_);
                const auto tail = tip + side * 5 * unit_;
                line({tail, middle - 5 * unit_}, {tip, middle}, border, 2 * unit_);
                line({tip, middle}, {tail, middle + 5 * unit_}, border, 2 * unit_);
            }
        }
    } else if (style_.target_style == "brackets") {
        for (const auto side : {-1.0f, 1.0f}) {
            for (const auto row : {-1.0f, 1.0f}) {
                const auto x = (side < 0 ? x0 : x1) + side * 3 * unit_;
                const auto y = (row < 0 ? y0 : y1) + row * 3 * unit_;
                line({x, y - row * 5 * unit_}, {x, y}, border, 1.5f * unit_);
                line({x, y}, {x - side * 7 * unit_, y}, border, 1.5f * unit_);
            }
        }
    } else if (style_.target_style == "glow") {
        for (int ring = 6; ring >= 1; --ring) {
            const auto step = static_cast<float>(ring);
            const auto distance = step * unit_;
            rect(x0 - distance, y0 - distance, x1 + distance, y1 + distance, border,
                 rounding + distance, unit_, 0.32f - step * 0.035f);
        }
    }
}

float Geometry::classic_health_width(bool show_name, std::string_view stat, float stat_size)
{
    const auto name_width = show_name ? extent(name_, fs_) : 0.0f;
    const auto stat_width = stat.empty() ? 0.0f : extent(stat, stat_size) + gap_;
    return std::max(std::clamp(style_.width, 24.0f, 600.0f) * unit_, name_width + stat_width + unit_ + fs_ * 0.9f);
}

void Geometry::classic_health(float y, float height, bool show_name, std::string_view stat, float stat_size)
{
    const auto width = classic_health_width(show_name, stat, stat_size);
    const auto color = style_.name_color;
    const auto pad_x = fs_ * 0.45f;
    const auto pad_y = fs_ * 0.12f;
    const auto left = -width / 2;
    const auto content_left = left + pad_x;
    const auto content_width = width - 2 * pad_x;
    const auto rail_height = style_.health ? std::clamp(style_.height, 2.0f, 10.0f) * unit_ : 0.0f;
    const auto rail_y = y + height - pad_y - rail_height;
    const auto text_middle = (y + pad_y + rail_y - (rail_height > 0 ? gap_ : 0.0f)) / 2;
    if (target_) {
        rect(left, y, -left, y + height, 0, fs_ * 0.35f, 0, 150.0f / 255);
        rect(left, y, -left, y + height, color, fs_ * 0.35f, std::max(1.5f, fs_ * 0.1f));
    }
    if (style_.health) {
        const auto radius = rail_height / 2;
        rect(content_left, rail_y, -content_left, rail_y + rail_height, color, radius, 0, 0.25f);
        const auto filled = content_left + content_width * static_cast<float>(style_.health->value / 100);
        rect(content_left, rail_y, filled, rail_y + rail_height, color, radius);
    }
    const auto stat_width = extent(stat, stat_size);
    if (show_name) {
        const auto [row, top] = text_height(name_, fs_);
        const auto available = content_width - (stat.empty() ? 0 : stat_width + gap_);
        label(name_, content_left, text_middle - row / 2 - top, fs_, available, "center", color, true);
    }
    if (!stat.empty()) {
        const auto [row, top] = text_height(stat, stat_size);
        label(stat, -content_left - stat_width, text_middle - row / 2 - top, stat_size,
              stat_width, "right", color, true);
    }
}

void Geometry::headline(float y, float height, bool show_name, std::string_view stat, float stat_size)
{
    const auto left = -width_ / 2;
    const auto stat_width = stat.empty() ? 0.0f : std::min(width_ * 0.47f, extent(stat, stat_size) + 2 * gap_);
    auto inset = 2 * gap_;
    const auto clock_name = style_.layout == "clock";
    const auto trails = style_.layout == "trails";
    const auto lifeline = style_.layout == "lifeline";
    const auto radius = (trails ? 2 : 3) * unit_;
    auto background = style_.background;
    auto border = style_.border;
    auto text = style_.name_color;
    auto stat_color = style_.low_health && style_.health ? style_.health->color : style_.text_color;
    if (clock_name) {
        stat_color = 0xe7bfc1;
    } else if (trails) {
        background = corpse_ ? 0x303a43 : 0x362d22;
        border = corpse_ ? 0x73818d : target_ ? 0xf0ba79 : 0x7f7762;
        stat_color = corpse_ ? 0x172634 : 0x30251c;
    } else if (lifeline) {
        background = style_.low_health ? 0x582b3b : 0x251d29;
        border = style_.low_health ? 0xee8fa1 : 0x5a414f;
        text = stat_color = 0xfff0f1;
    }
    if (!clock_name) {
        rect(left, y, -left, y + height, background, radius);
        rect(left, y, -left, y + height, border, radius, unit_);
    }
    if (trails) {
        rect(left, y + unit_, left + 3 * unit_, y + height - unit_, corpse_ ? 0xa8b8c6 : style_.name_color);
        inset += unit_;
    }
    if (show_name) {
        const auto [row, top] = text_height(name_, fs_);
        label(name_, left + inset, y + (height - row) / 2 - top, fs_,
              std::max(0.0f, width_ - inset - stat_width - gap_), "left", text, true);
    }
    if (!stat.empty()) {
        const auto [row, top] = text_height(stat, stat_size);
        const auto chip_left = -left - gap_ - stat_width;
        const auto stat_y = y + (height - row) / 2 - top;
        if (trails) {
            rect(chip_left, stat_y - unit_, -left - gap_, stat_y + row + unit_,
                 corpse_ ? 0xa9bbc9 : 0xeed399, 2 * unit_);
        }
        label(stat, chip_left, stat_y, stat_size, stat_width, trails ? "center" : "right", stat_color, !trails);
    }
    if (target_ && !clock_name && style_.target_style != "arrow") target_trim(left, y, -left, y + height, radius);
}

float Geometry::warder_badge_width(std::string_view stat, float stat_size)
{
    return std::max(44 * unit_, std::max(extent("PET", tag_font_), extent(stat, stat_size)) + 4 * gap_);
}

void Geometry::warder_shell(float y, float height, bool show_name, std::string_view stat, float stat_size)
{
    constexpr std::uint32_t mint = 0x9bdec9;
    constexpr std::uint32_t mint_ink = 0x14332e;
    const auto left = -width_ / 2, right = width_ / 2;
    const auto badge_width = std::min(width_ * 0.46f, warder_badge_width(stat, stat_size));
    const auto split = left + badge_width;
    const auto radius = std::min(8 * unit_, badge_width / 2);
    const auto bottom = y + height;
    rect(left, y, right, bottom, 0x122927, radius);
    rect(left, y, split, bottom, mint, radius);
    rect(left + radius, y, split, bottom, mint);
    rect(left, y, right, bottom, 0x7dcab9, radius, unit_);

    const auto [tag_height, tag_top] = text_height("PET", tag_font_);
    const auto [stat_height, stat_top] = text_height(stat, stat_size);
    const auto badge_height = tag_height + (stat.empty() ? 0.0f : stat_height + unit_);
    const auto badge_y = y + (height - badge_height) / 2;
    label("PET", left + unit_, badge_y - tag_top, tag_font_, badge_width - 2 * unit_, "center", mint_ink, false);
    if (!stat.empty())
        label(stat, left + unit_, badge_y + tag_height + unit_ - stat_top, stat_size,
              badge_width - 2 * unit_, "center", mint_ink, false);

    const auto body_left = split + 3 * unit_, body_right = right - 3 * unit_;
    if (show_name) {
        const auto [name_height, name_top] = text_height(name_, fs_);
        const auto name_y = style_.health ? y + 2 * unit_ : y + (height - name_height) / 2;
        label(name_, body_left, name_y - name_top, fs_, body_right - body_left, "left", 0xe5f8ee, true);
    }
    if (style_.health) {
        const auto rail_height = std::clamp(style_.height, 3.0f, 10.0f) * unit_;
        const auto rail_bottom = bottom - 3 * unit_;
        const auto rail_y = show_name ? rail_bottom - rail_height : y + (height - rail_height) / 2;
        const auto rail_radius = std::min(2 * unit_, rail_height / 2);
        rect(body_left, rail_y, body_right, rail_y + rail_height, 0x182e2b, rail_radius);
        const auto inner_left = body_left + unit_, inner_right = body_right - unit_;
        const auto fill_right = inner_left + (inner_right - inner_left) * static_cast<float>(style_.health->value / 100);
        fill(inner_left, rail_y + unit_, fill_right, rail_y + rail_height - unit_,
             style_.health->color, std::max(0.0f, rail_radius - unit_));
        rect(body_left, rail_y, body_right, rail_y + rail_height, 0x548a7f, rail_radius, unit_);
    }
    if (target_ && style_.target_style != "arrow") target_trim(left, y, right, bottom, radius);
}

void Geometry::clock(float y, float height, float width)
{
    const auto& cast = *style_.cast;
    const auto left = -width / 2, right = width / 2;
    const auto timer_size = std::min(256.0f, fs_ * 1.18f);
    const auto timer_width = style_.cast_timer.empty() ? 0.0f :
        std::min(width * 0.46f, std::max(43 * unit_, extent(style_.cast_timer, timer_size) + gap_ * 4));
    const auto chip_right = right - 5 * unit_;
    const auto chip_left = chip_right - timer_width;
    const auto rail_left = left + 8 * unit_;
    const auto rail_right = timer_width > 0 ? chip_left - 6 * unit_ : chip_right;
    const auto rail_width = std::max(0.0f, rail_right - rail_left);
    const auto rail_height = 5 * unit_;
    const auto rail_y = y + height - rail_height - 4 * unit_;
    const auto rounding = 5 * unit_;
    rect(left, y, right, y + height, 0x182a43, rounding);
    rect(left, y, right, y + height, 0x7898df, rounding, unit_);
    if (rail_width > 0) {
        rect(rail_left, rail_y, rail_right, rail_y + rail_height, 0x223554, unit_);
        const auto filled = rail_left + rail_width * static_cast<float>(cast.value / 100);
        const auto step = 12 * unit_;
        for (auto x = rail_left; x < filled; x += step)
            rect(x, rail_y, std::min(x + 10 * unit_, filled), rail_y + rail_height, cast.color);
        const auto [spell_height, spell_top] = text_height(cast.text, tag_font_);
        label(cast.text, rail_left, y + (rail_y - y - spell_height) / 2 - spell_top,
              tag_font_, rail_width, "left", 0xe4eeff, true);
    }
    if (timer_width > 0) {
        rect(chip_left, y + 4 * unit_, chip_right, y + height - 4 * unit_, 0xa6c7ff, 4 * unit_);
        const auto [timer_height, timer_top] = text_height(style_.cast_timer, timer_size);
        label(style_.cast_timer, chip_left + unit_, y + (height - timer_height) / 2 - timer_top,
              timer_size, timer_width - 2 * unit_, "center", 0x121f3a, false);
    }
    if (target_ && style_.target_style != "arrow") target_trim(left, y, right, y + height, rounding);
}

void Geometry::draw_bar(const std::optional<Bar>& value, float y0, float height, float width, std::string_view align,
                        bool primary, bool is_health, bool show_text, bool rail)
{
    if (!value) return;
    const auto x0 = -width / 2, x1 = width / 2, y1 = y0 + height;
    if (rail) {
        const auto rounding = std::min(height / 2, 2 * unit_);
        rect(x0, y0, x1, y1, style_.background, rounding);
        fill(x0, y0, x0 + width * static_cast<float>(value->value / 100), y1, value->color, rounding);
        return;
    }
    const auto edge = std::min({style_.border_width * unit_, (height - unit_) / 2, (width - unit_) / 2});
    const auto rounding = std::min(style_.rounding * unit_, height / 2);
    const auto border = style_.border, bg = style_.background;
    const auto out = ornament_;
    if (style_.frame_style == "bevel") {
        rect(x0 - out, y0 - out, x1 + out, y1 + out, tone(border, 0.45f));
        line({x0 - out, y0 - out}, {x1 + out, y0 - out}, tone(border, 1.85f), 1.5f * unit_);
        line({x0 - out, y0 - out}, {x0 - out, y1 + out}, tone(border, 1.4f), 1.5f * unit_);
        line({x0 - out, y1 + out}, {x1 + out, y1 + out}, 0, 1.5f * unit_);
        line({x1 + out, y0 - out}, {x1 + out, y1 + out}, 0, 1.5f * unit_);
    } else if (style_.frame_style == "glass") {
        const auto radius = std::max(rounding, height * 0.35f);
        rect(x0 - out, y0 - out, x1 + out, y1 + out, 0x060b13, radius, 0, 0.88f);
        rect(x0 - out, y0 - out, x1 + out, y1 + out, 0xb4d1e8, radius, unit_, 0.32f);
    } else if (style_.frame_style == "runic") {
        const auto middle = (y0 + y1) / 2;
        const auto cut = std::min(height / 2 + out, 7 * unit_);
        const std::initializer_list<Point> points{{x0 - out + cut, y0 - out}, {x1 + out - cut, y0 - out},
            {x1 + out, middle}, {x1 + out - cut, y1 + out}, {x0 - out + cut, y1 + out}, {x0 - out, middle}};
        polygon(points, tone(border, 0.45f));
        polygon(points, border, 1.4f * unit_);
        if (primary) {
            for (const float side : {-1.0f, 1.0f}) {
                const Point center{(side < 0 ? x0 : x1) + side * 10 * unit_, middle};
                diamond(center, 5 * unit_, border);
                circle(center, 1.6f * unit_, bg);
            }
        }
    }
    rect(x0, y0, x1, y1, bg, rounding, 0, style_.frame_style == "minimal" ? 0.45f : 1.0f);
    const auto ix = x0 + edge, iy = y0 + edge, iw = width - 2 * edge, ih = height - 2 * edge;
    const auto right = ix + iw * static_cast<float>(value->value / 100);
    if (style_.texture == "segments") {
        const auto count = std::clamp(static_cast<int>(std::floor(iw / std::max(2.0f, 3 * unit_))), 1, 10);
        const auto segment = iw / static_cast<float>(count);
        const auto segment_gap = std::min(1.5f * unit_, 0.25f * segment);
        for (int i = 0; i < count; ++i) {
            const auto left = ix + static_cast<float>(i) * segment;
            fill(left, iy, std::min(right, left + segment - (i + 1 < count ? segment_gap : 0)), iy + ih, value->color, 0);
        }
    } else fill(ix, iy, right, iy + ih, value->color, std::max(0.0f, rounding - edge));
    if (style_.frame_style == "minimal") line({x0, y1}, {x1, y1}, border, std::max(0.5f, edge));
    else if (edge > 0) rect(x0 + edge / 2, y0 + edge / 2, x1 - edge / 2, y1 - edge / 2, border, rounding, edge);
    if (primary && target_) target_trim(x0, y0, x1, y1, rounding);

    auto text_x = x0 + gap_, text_width = width - 2 * gap_;
    if (is_health && reserved_ > 0) {
        text_x = align == "left" ? x0 + gap_ : x1 - reserved_;
        text_width = reserved_ - gap_;
    }
    if (show_text && !value->text.empty()) {
        const auto [th, above] = text_height(value->text, bar_font_);
        label(value->text, text_x, y0 + (height - th) / 2 - above, bar_font_, text_width, align, style_.text_color, true);
    }
    if (inside_ && is_health) {
        const auto nx = align == "left" ? x0 + reserved_ + gap_ : x0 + gap_;
        const auto [nh, above] = text_height(name_, fs_);
        label(name_, nx, y0 + (height - nh) / 2 - above, fs_, name_width_, style_.text_align, style_.name_color, true);
    }
}

void Geometry::rich_headline(float y, float height, bool show_name, std::string_view stat, float stat_size)
{
    const bool vanguard = style_.layout == "vanguard";
    const bool beacon = style_.layout == "beacon";
    const auto unit = std::min(unit_, width_ / 96);
    const auto left = -width_ / 2;
    const auto right = -left;
    const auto bottom = y + height;
    const auto middle = y + height / 2;
    const auto rail_height = style_.health ? std::clamp(style_.height * unit_, 2 * unit, 10 * unit) : 0.0f;
    const auto art_width = (beacon ? 40 : 36) * unit;
    const auto art_center = Point{left + art_width / 2 + 2 * unit, middle};
    const auto bevel = 8 * unit;
    const auto text_left = left + art_width + 6 * unit;
    const auto text_right = right - 12 * unit;
    const auto content_width = text_right - text_left;
    const auto accent = vanguard ? 0xefb981u : beacon ? 0xffda91u : 0xd3adf5u;
    const auto rail_background = vanguard ? 0x50383au : beacon ? 0x29494cu : 0x433558u;

    if (vanguard) {
        const std::initializer_list<Point> face{
            {left + bevel, y}, {right - bevel, y}, {right, y + bevel}, {right, bottom - bevel},
            {right - bevel, bottom}, {left + bevel, bottom}, {left, bottom - bevel}, {left, y + bevel}};
        polygon(face, 0x27212b);
        polygon(face, 0x9c674f, unit);
        line({left + art_width, y + 2 * unit}, {right - bevel, y + 2 * unit}, 0xecae7b, unit);
        const auto [cx, cy] = art_center;
        const auto radius = std::min(13 * unit, height * 0.38f);
        const std::initializer_list<Point> shield{
            {cx, cy - radius}, {cx + radius, cy - radius * 0.5f}, {cx + radius * 0.75f, cy + radius * 0.45f},
            {cx, cy + radius}, {cx - radius * 0.75f, cy + radius * 0.45f}, {cx - radius, cy - radius * 0.5f}};
        polygon(shield, 0x834c3c);
        polygon({{cx, cy - radius}, {cx + radius, cy - radius * 0.5f}, {cx + radius * 0.75f, cy + radius * 0.45f},
                 {cx, cy + radius}}, 0xb77653);
        polygon(shield, accent, 1.3f * unit);
        line({cx, cy - radius * 0.5f}, {cx, cy + radius * 0.48f}, 0xffe0a9, 1.4f * unit);
        line({cx - radius * 0.37f, cy - radius * 0.19f}, {cx + radius * 0.37f, cy - radius * 0.19f},
             0xffe0a9, 1.4f * unit);
    } else if (beacon) {
        const auto radius = std::min(14 * unit, height * 0.36f);
        const auto [cx, cy] = art_center;
        rect(left, y, right, bottom, 0x133535, height * 0.28f);
        rect(left, y, right, bottom, 0x57857c, height * 0.28f, unit);
        rect(left + 3 * unit, y + 3 * unit, left + art_width + unit, bottom - 3 * unit,
             0x214a46, height * 0.23f);
        circle(art_center, radius, 0xab966b, unit);
        diamond(art_center, radius * 0.7f, 0xde9f57);
        polygon({{cx - radius * 0.66f, cy}, {cx, cy - radius * 0.7f}, {cx + radius * 0.66f, cy}}, accent);
        diamond(art_center, radius * 0.22f, 0x28463f);
        line({cx, cy - radius - unit}, {cx, cy - radius - 4 * unit}, accent, unit);
        line({cx, cy + radius + unit}, {cx, cy + radius + 4 * unit}, accent, unit);
    } else {
        const auto cut = 12 * unit;
        const std::initializer_list<Point> face{
            {left + cut, y}, {right - cut, y}, {right, middle},
            {right - cut, bottom}, {left + cut, bottom}, {left, middle}};
        polygon(face, 0x261d38);
        polygon({{left + cut, y}, {right - cut, y}, {right, middle}, {right - cut, middle},
                 {left, middle}}, 0x39284f);
        polygon({{left + cut, y}, {left + art_width + unit, y + 2 * unit}, {left + art_width - 8 * unit, bottom},
                 {left + cut, bottom}, {left, middle}}, 0x4e3268);
        const auto stroke = std::min(style_.border_width * unit_, 3 * unit);
        if (stroke > 0) polygon(face, style_.border, stroke);
        const auto [cx, cy] = art_center;
        const auto radius = std::min(12 * unit, height * 0.36f);
        diamond(art_center, radius, 0xab75d7);
        triangle({cx, cy - radius}, {cx + radius, cy}, {cx, cy + radius}, 0x7c519f);
        line({cx - radius, cy}, {cx + radius, cy}, accent, unit);
        diamond(art_center, radius * 0.28f, 0xf4dcff);
    }

    const auto rail_y = bottom - 5 * unit - rail_height;
    const auto text_middle = style_.health ? (y + rail_y) / 2 : middle;
    const auto stat_width = std::min(content_width * 0.60f, extent(stat, stat_size) + 2 * unit);
    if (show_name) {
        const auto [row, top] = text_height(name_, fs_);
        label(name_, text_left, text_middle - row / 2 - top, fs_,
              content_width - (stat.empty() ? 0 : stat_width + 3 * unit), style_.text_align, style_.name_color, true);
    }
    if (!stat.empty()) {
        const auto [row, top] = text_height(stat, stat_size);
        label(stat, text_right - stat_width, text_middle - row / 2 - top, stat_size,
              stat_width, "right", style_.low_health && style_.health ? style_.health->color : accent, true);
    }

    if (style_.health) {
        // Keep the incoming health semantics and bar texture while placing the rail inside the artwork.
        const auto radius = std::min(2 * unit, rail_height / 2);
        const auto progress = text_left + content_width * static_cast<float>(style_.health->value / 100);
        rect(text_left, rail_y, text_right, rail_y + rail_height, rail_background, radius);
        if (style_.texture == "segments") {
            constexpr int segments = 6;
            const auto stride = content_width / segments;
            for (int i = 0; i < segments; ++i) {
                const auto x = text_left + static_cast<float>(i) * stride;
                if (x >= progress) break;
                const auto end = x + stride - (i + 1 == segments ? 0 : unit);
                fill(x, rail_y, std::min(progress, end), rail_y + rail_height, style_.health->color, radius);
            }
        } else fill(text_left, rail_y, progress, rail_y + rail_height, style_.health->color, radius);
    }
    if (target_ && style_.target_style != "arrow") target_trim(left, y, right, bottom, 2 * unit);
}

std::optional<PlateModel> Geometry::build()
{
    const auto clock_layout = style_.layout == "clock";
    const auto lifeline = style_.layout == "lifeline";
    const auto warder = style_.layout == "warder";
    const auto trails = style_.layout == "trails";
    const auto rich = style_.layout == "vanguard" || style_.layout == "beacon" || style_.layout == "blackglass";
    const auto classic_health_layout = style_.layout == "classic_health";
    const auto integrated_health = warder || rich || classic_health_layout;
    const auto headline_layout = clock_layout || lifeline || integrated_health || trails;
    auto& subtitle = drawing_.subtitle;
    subtitle = style_.subtitle;
    const auto& level = style_.level;
    const bool level_below = !level.empty() && style_.health && style_.level_position == "below";
    std::size_t level_prefix = 0;
    if (!level.empty() && !level_below) {
        if (subtitle.empty()) subtitle = level;
        else {
            subtitle.insert(0, " | ");
            subtitle.insert(0, level);
        }
        level_prefix = level.size();
    }
    name_ = style_.name;
    const bool show_name = style_.show_name && !name_.empty();
    inside_ = show_name && !headline_layout && style_.name_position == "inside" && style_.health;
    const auto stat = trails ? std::string_view(style_.head_detail) :
        style_.health ? std::string_view(style_.health->text) : std::string_view{};
    const auto stat_size = classic_health_layout ? bar_font_ :
        std::min(256.0f, fs_ * (lifeline || integrated_health ? 1.2f : 0.85f));
    const bool show_caption = show_name && !style_.secondary_caption.empty();
    if (style_.full_names) {
        if (show_name) {
            name_.insert(0, style_.name_prefix);
            name_.append(style_.name_suffix);
            // The standard caption remains eligible if the canvas cannot hold the complete line.
            if (name_.size() > game::kCanvasMaxTextBytes) return std::nullopt;
            auto required = extent(name_, fs_) + unit_;
            // Allow for the adjacent stat and artwork before sizing the rest of the plate.
            if (inside_) {
                required += 2 * gap_;
                if (!stat.empty()) required += extent(stat, bar_font_) + 2 * gap_;
            } else if (warder) {
                required += warder_badge_width(stat, stat_size) + 6 * unit_;
            } else if (rich) {
                required += (style_.layout == "beacon" ? 58 : 54) * unit_;
                if (!stat.empty()) required += extent(stat, stat_size) + 5 * unit_;
            } else if (headline_layout && !classic_health_layout) {
                required += 3 * gap_ + (trails ? unit_ : 0);
                if (!stat.empty()) required += extent(stat, stat_size) + 2 * gap_;
            }
            width_ = std::max(width_, required);
        }
        if (classic_health_layout)
            width_ = std::max(width_, classic_health_width(show_name, stat, stat_size));
        if (show_caption) width_ = std::max(width_, extent(style_.secondary_caption, tag_font_) + unit_);
        if (width_ >= 4096) return std::nullopt;
    }
    set_body_width();
    if (inside_ && !style_.health->text.empty()) {
        reserved_ = std::min(width_ / 2, extent(style_.health->text, bar_font_) + gap_ * 2);
    }
    name_width_ = inside_ ? std::max(0.0f, width_ - reserved_ - gap_ * 2) : width_;
    const Badge* fallback = nullptr;
    if (!style_.full_names && show_name && (!style_.name_prefix.empty() || !style_.name_suffix.empty())) {
        const auto decorated = fit(name_, fs_, name_width_, style_.name_prefix, style_.name_suffix);
        if (!decorated.empty()) name_.assign(decorated);
        else if (style_.name_fallback_badge) fallback = &*style_.name_fallback_badge;
    }

    const bool side = style_.badge_position == "left" || style_.badge_position == "right";
    const auto badge_scale = std::clamp(style_.badge_scale, 0.5f, 2.5f);
    const auto badge_gap = gap_ * badge_scale;
    const auto badge_limit = side ? std::min(width_, 140 * unit_) : width_;
    const auto badge_size = std::min(std::max(14 * unit_, fs_ * 0.8f) * badge_scale,
                                     std::max(unit_, badge_limit - 2 * badge_gap));
    const auto badge_font = std::clamp(tag_font_ * badge_scale, 4.0f, 256.0f);
    std::array<BadgeLayout, max_badges> badges{};
    std::size_t badge_count = 0;
    float column_width = 0;
    const auto add_badge = [&](const Badge& data) {
        if (badge_count >= badges.size()) return;
        const auto icon_width = data.text_only ? 0.0f : badge_size;
        const auto available = std::max(0.0f, badge_limit - icon_width - badge_gap * (data.text_only ? 2 : 3));
        const auto measured_width = extent(data.text, badge_font);
        const bool fit_label = data.text_only || data.icon == "eye" || data.icon == "peace" || data.icon == "sleep";
        const auto size = fit_label && measured_width > available
            ? std::max(4.0f, badge_font * available / measured_width) : badge_font;
        const auto label_width = std::min(size == badge_font ? measured_width : extent(data.text, size), available);
        const auto padding = badge_gap * (data.text.empty() || data.text_only ? 2 : 3);
        const auto bw = std::min(badge_limit, icon_width + padding + label_width);
        badges[badge_count++] = {&data, bw, size, icon_width};
        column_width = std::max(column_width, bw);
    };
    if (fallback) add_badge(*fallback);
    for (const auto& badge : std::span(style_.badges).first(style_.badge_count)) add_badge(badge);
    auto badge_layout = std::span(badges).first(badge_count);
    if (!style_.health && !style_.resource && !style_.cast && !show_name && subtitle.empty() && badge_layout.empty()) {
        plate_.hide = true;
        return plate_;
    }

    const auto marker = target_ && (classic_health_layout || style_.target_style == "arrow") ?
        (classic_health_layout ? fs_ * 0.9f : 10 * unit_) : 0.0f;
    auto y = marker;
    const auto rows = [&](float at) {
        auto row = at;
        float x = 0;
        for (auto& badge : badge_layout) {
            if (x > 0 && x + badge.width > width_) { x = 0; row += badge_size + badge_gap; }
            badge.x = x - width_ / 2;
            badge.y = row;
            x += badge.width + badge_gap;
        }
        return badge_layout.empty() ? at : row + badge_size + badge_gap;
    };
    if (style_.badge_position == "above") y = rows(y);
    const auto body_top = y;
    const auto text_row = [&](std::string_view text, float font) {
        const auto [height, top] = text_height(text, font);
        const auto at = y - top;
        y += height + unit_ + row_gap_;
        return at;
    };
    const auto show_headline = headline_layout && (show_name || !stat.empty() || (integrated_health && style_.health));
    auto head_height = 0.0f;
    if (show_headline) {
        head_height = std::max(text_height(name_, fs_).first, text_height(stat, stat_size).first) + 3 * gap_;
        if (classic_health_layout) {
            const auto rail = style_.health ? std::clamp(style_.height, 2.0f, 10.0f) * unit_ + gap_ : 0.0f;
            head_height = std::max(text_height(name_, fs_).first, text_height(stat, stat_size).first) +
                fs_ * 0.24f + rail;
        } else if (warder) {
            auto badge_height = text_height("PET", tag_font_).first + 2 * gap_;
            if (!stat.empty()) badge_height += text_height(stat, stat_size).first + unit_;
            const auto body_height = fs_ + (style_.health ? std::clamp(style_.height, 3.0f, 10.0f) * unit_ : 0) +
                3 * gap_;
            head_height = std::max({head_height, badge_height, body_height});
        } else if (rich) {
            head_height = std::max(head_height, std::max(fs_ * 1.1f, stat_size) + 9 * gap_);
        }
    }
    auto heading_y = y;
    if (show_headline) y += head_height + gap_;
    auto name_y = y;
    auto caption_y = y;
    auto caption_font = tag_font_;
    if (show_caption && !style_.full_names) {
        const auto caption_width = extent(style_.secondary_caption, caption_font);
        if (caption_width > width_) caption_font = std::clamp(caption_font * width_ / caption_width,
                                                              std::min(8.0f * unit_, tag_font_), tag_font_);
    }
    if (show_headline && show_caption) caption_y = text_row(style_.secondary_caption, caption_font);
    if (show_name && !show_headline && style_.name_position != "below" && !inside_) {
        name_y = text_row(name_, fs_);
        if (show_caption) caption_y = text_row(style_.secondary_caption, caption_font);
    }
    auto subtitle_y = y;
    if (!subtitle.empty()) subtitle_y = text_row(subtitle, tag_font_);
    const auto bar_height = [&](const std::optional<Bar>& value, float height, bool show_text = true) {
        if (!value) return 0.0f;
        auto h = std::clamp(height, 1.0f, 80.0f) * unit_;
        if (show_text && !value->text.empty()) h = std::max(h, text_height(value->text, bar_font_).first + gap_ + unit_);
        return h;
    };
    const auto health_rail = headline_layout && (!trails || !style_.health || style_.health->text.empty());
    const auto resource_rail = (lifeline || warder) && (!style_.resource || style_.resource->text.empty());
    auto hh = integrated_health ? 0.0f : bar_height(style_.health, style_.height, !health_rail);
    const auto mh = bar_height(style_.resource, style_.mana_height, !resource_rail);
    auto ch = bar_height(style_.cast, style_.cast_height, !clock_layout);
    if (clock_layout && style_.cast)
        ch = std::max(ch, std::min(256.0f, fs_ * 1.18f) + 5 * gap_);
    if (inside_) hh = std::max(hh, text_height(name_, fs_).first + gap_ + unit_);
    auto hy = y;
    y += hh;
    if (inside_ && show_caption) {
        y += row_gap_;
        caption_y = text_row(style_.secondary_caption, caption_font);
    }
    auto level_y = y;
    if (level_below) {
        const auto [height, top] = text_height(level, tag_font_);
        level_y = y + row_gap_ - top;
        y += row_gap_ + height + unit_;
    }
    if (style_.health && style_.resource && !integrated_health) y += row_gap_;
    auto my = y;
    y += mh;
    if (style_.cast && clock_layout) y += style_.cast_gap * unit_;
    else if (style_.cast && (style_.health || style_.resource)) y += style_.cast_gap * unit_ + ornament_ * 2;
    auto cy = y;
    y += ch;
    if (show_name && !show_headline && style_.name_position == "below") {
        if (style_.health || style_.resource || style_.cast) y += row_gap_;
        name_y = text_row(name_, fs_);
        if (show_caption) caption_y = text_row(style_.secondary_caption, caption_font);
        y -= row_gap_;
    }
    if (side && !badge_layout.empty()) {
        const auto column_height = static_cast<float>(badge_layout.size()) * (badge_size + badge_gap) - badge_gap;
        const auto body_height = y - body_top;
        const auto shift = std::max(0.0f, (column_height - body_height) / 2);
        heading_y += shift;
        name_y += shift; caption_y += shift; subtitle_y += shift; level_y += shift; hy += shift; my += shift; cy += shift;
        const auto top = body_top + std::max(0.0f, (body_height - column_height) / 2);
        auto decoration = style_.frame_style == "runic" ? 17 * unit_ : ornament_ + 2 * unit_;
        if (target_ && style_.target_style == "glow") decoration = std::max(decoration, 9 * unit_);
        auto side_edge = body_width_ / 2 + decoration;
        if (chevron_right_ > 0) {
            float fringe = 0;
            if (style_.frame_style != "minimal") {
                fringe = 1;
                if (style_.frame_style == "bevel" || style_.frame_style == "runic") fringe += unit_ / 2;
            }
            side_edge = std::max(side_edge, chevron_right_ + fringe);
        }
        for (std::size_t i = 0; i < badge_layout.size(); ++i) {
            auto& b = badge_layout[i];
            b.x = style_.badge_position == "left" ? -side_edge - badge_gap - column_width : side_edge + badge_gap;
            b.y = top + static_cast<float>(i) * (badge_size + badge_gap);
        }
    } else if (style_.badge_position == "below" && !badge_layout.empty()) rows(y + row_gap_);

    if (marker > 0) {
        if (classic_health_layout) {
            const auto half = fs_ * 0.4f;
            triangle({-half, 0}, {half, 0}, {0, half * 1.2f}, style_.name_color);
        } else {
            triangle({-3.5f * unit_, unit_}, {3.5f * unit_, unit_}, {0, 7.3f * unit_}, style_.border);
        }
    }
    for (const auto& b : badge_layout) {
        const auto& data = *b.data;
        const auto bx = b.x, by = b.y;
        if (style_.frame_style != "minimal") rect(bx, by, bx + b.width, by + badge_size, style_.background, 2 * unit_);
        if (style_.frame_style == "bevel" || style_.frame_style == "runic") {
            rect(bx, by, bx + b.width, by + badge_size, style_.border, unit_, unit_);
        }
        const Point center{bx + badge_gap + badge_size / 2, by + badge_size / 2};
        if (b.icon_width > 0 && !(data.spell_icon && image_icon(*data.spell_icon, center, badge_size * 0.45f))) {
            vector_icon(data.icon, center, badge_size * 0.35f, data.color);
        }
        const auto text_x = bx + badge_gap + (b.icon_width > 0 ? b.icon_width + badge_gap : 0);
        label(data.text, text_x, by + (badge_size - b.font) / 2, b.font,
              std::max(0.0f, bx + b.width - badge_gap - text_x), "left", data.color, false);
    }
    if (show_headline) {
        if (classic_health_layout) classic_health(heading_y, head_height, show_name, stat, stat_size);
        else if (warder) warder_shell(heading_y, head_height, show_name, stat, stat_size);
        else if (rich) rich_headline(heading_y, head_height, show_name, stat, stat_size);
        else headline(heading_y, head_height, show_name, stat, stat_size);
    }
    if (!integrated_health)
        draw_bar(style_.health, hy, hh, width_, style_.health_text_align, !show_headline, true, !health_rail, health_rail);
    draw_bar(style_.resource, my, mh, width_, style_.health_text_align, !show_headline && !style_.health, false,
             !resource_rail, resource_rail);
    if (clock_layout && style_.cast) clock(cy, ch, cast_width_);
    else draw_bar(style_.cast, cy, ch, cast_width_, style_.cast_text_align,
                  !show_headline && !style_.health && !style_.resource, false);
    if (show_name && !inside_ && !show_headline)
        label(name_, -width_ / 2, name_y, fs_, width_, style_.text_align, style_.name_color, true);
    if (show_caption) label(style_.secondary_caption, -width_ / 2, caption_y, caption_font, width_,
                            style_.text_align, style_.text_color, true);
    label(subtitle, -width_ / 2, subtitle_y, tag_font_, width_, style_.text_align, style_.text_color, true,
          level_prefix, style_.level_color);
    if (level_below) label(level, -width_ / 2, level_y, tag_font_, width_, style_.text_align, style_.level_color, true);

    if (failed_ || plate_.vertex_cost > game::kCanvasMaxModelVertices) {
        drawing_.discard(plate_);
        return std::nullopt;
    }
    const auto commands = drawing_.commands().subspan(plate_.first_command);
    if (commands.empty()) {
        plate_.hide = true;
        return plate_;
    }
    const auto width = ink_.right - ink_.left, height = ink_.bottom - ink_.top;
    if (width < 0.01f || width > 4096 || height < 0.01f || height > 4096) {
        drawing_.discard(plate_);
        return std::nullopt;
    }
    const auto dy = -ink_.bottom - style_.offset_y * unit_;
    for (auto& c : commands) {
        if (c.kind == game::CanvasCommandKind::Text || c.kind == game::CanvasCommandKind::Circle ||
            c.kind == game::CanvasCommandKind::CircleFilled) c.y += dy;
        else { c.y0 += dy; c.y1 += dy; }
        if (c.kind == game::CanvasCommandKind::TriangleFilled) c.y2 += dy;
    }
    plate_.bounds = {ink_.left, ink_.top + dy, width, height};
    plate_.stack = style_.stack;
    plate_.stack_gap = style_.stack_gap * unit_;
    plate_.max_stack = style_.max_stack * unit_;
    plate_.through_walls = style_.through_walls;
    plate_.clickable = style_.clickable;
    plate_.command_count = commands.size();
    return plate_;
}

} // namespace

std::optional<PlateModel> render(const PlateStyle& style, const game::NameplateCanvasFrame& frame,
                                 const game::NameplateCanvasCandidate& actor, const game::NameplateCanvasRegistry& registry,
                                 FrameDrawing& drawing)
{
    if (frame.font < 0 || frame.font > 6) return std::nullopt;
    return Geometry(style, frame, actor, registry, drawing).build();
}

} // namespace hailstone::app::nameplates::detail
