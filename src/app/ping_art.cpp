// Adapted from Beacon 0.2.3, Copyright (c) 2026 Fryguy, MIT. See THIRD_PARTY.md.
#include "app/ping_art.h"

#include <cmath>
#include <initializer_list>
#include <numbers>

namespace hailstone::app::ping_art {
namespace {

constexpr ImU32 gold = IM_COL32(248, 218, 151, 255);
constexpr ImU32 bronze = IM_COL32(162, 131, 82, 255);
constexpr ImU32 ink = IM_COL32(7, 13, 23, 255);
constexpr float pi = std::numbers::pi_v<float>;

constexpr ImU32 alpha(ImU32 color, unsigned int opacity) {
    return (color & ~IM_COL32_A_MASK) | (opacity << IM_COL32_A_SHIFT);
}

ImVec2 radial(ImVec2 c, float r, float angle) {
    return {c.x + r * std::cos(angle), c.y + r * std::sin(angle)};
}

void diamond(ImDrawList *draw, ImVec2 c, float r, ImU32 color) {
    draw->AddQuadFilled({c.x, c.y - r}, {c.x + r, c.y}, {c.x, c.y + r}, {c.x - r, c.y}, color);
}

void tag(ImDrawList *draw, ImVec2 top, const char *text, ImU32 color, bool framed) {
    if (!text || !*text)
        return;
    const ImVec2 size = ImGui::CalcTextSize(text);
    const float pad = framed ? 5.0f : 3.0f;
    const ImVec2 pos{std::round(top.x - size.x * 0.5f), std::round(top.y + pad)};
    const ImVec2 a{pos.x - 8, pos.y - pad};
    const ImVec2 b{pos.x + size.x + 8, pos.y + size.y + pad};
    draw->AddRectFilled(a, b, alpha(ink, framed ? 230 : 198), 4);
    if (framed)
        draw->AddRect(a, b, alpha(gold, 125), 4);
    draw->AddText({pos.x + 1, pos.y + 1}, IM_COL32_BLACK, text);
    draw->AddText(pos, color, text);
}

} // namespace

ImU32 tone(game::pings::Kind kind) {
    switch (kind) {
    case game::pings::Kind::Danger:
        return IM_COL32(255, 112, 102, 255);
    case game::pings::Kind::Assist:
        return IM_COL32(255, 173, 100, 255);
    case game::pings::Kind::Move:
        return IM_COL32(93, 227, 202, 255);
    case game::pings::Kind::Mana:
        return IM_COL32(112, 197, 255, 255);
    case game::pings::Kind::Regroup:
        return IM_COL32(202, 161, 255, 255);
    case game::pings::Kind::Camp:
        return IM_COL32(255, 218, 121, 255);
    case game::pings::Kind::Clear:
        return gold;
    }
    return gold;
}

void icon(ImDrawList *draw, game::pings::Kind kind, ImVec2 center, float size) {
    const ImU32 color = tone(kind);
    const float u = size / 40;
    const auto p = [center, u](float x, float y) -> ImVec2 { return {center.x + x * u, center.y + y * u}; };
    switch (kind) {
    case game::pings::Kind::Danger:
        draw->AddTriangle(p(0, -16), p(17, 14), p(-17, 14), color, 4 * u);
        draw->AddLine(p(0, -6), p(0, 3), color, 4 * u);
        draw->AddCircleFilled(p(0, 8), 2.2f * u, color);
        break;
    case game::pings::Kind::Assist:
        for (float dir : {-1.0f, 1.0f}) {
            const auto blade = [p, dir](float x, float y) { return p(x * dir, y); };
            draw->AddLine(blade(-13, -13), blade(7, 7), ink, 10 * u);
            draw->AddLine(blade(-13, -13), blade(7, 7), color, 7 * u);
            draw->AddTriangleFilled(blade(-17, -17), blade(-13 + 3 * dir, -13 - 3 * dir),
                                    blade(-13 - 3 * dir, -13 + 3 * dir), color);
            draw->AddLine(blade(-13, -13), blade(-2, -2), alpha(ink, 165), 1.5f * u);
            draw->AddLine(blade(9, 9), blade(15, 15), color, 5 * u);
            draw->AddLine(blade(3, 14), blade(14, 3), color, 3.5f * u);
        }
        break;
    case game::pings::Kind::Move:
        draw->AddTriangleFilled(p(-18, -3), p(17, -17), p(-2, 2), color);
        draw->AddTriangleFilled(p(-2, 2), p(17, -17), p(3, 18), color);
        draw->AddTriangleFilled(p(-9, -3), p(9, -9), p(-1, 0), ink);
        draw->AddLine(p(-16, 15), p(-7, 6), color, 3 * u);
        draw->AddLine(p(-17, 7), p(-13, 3), color, 2.5f * u);
        draw->AddLine(p(-8, 17), p(-4, 13), color, 2.5f * u);
        break;
    case game::pings::Kind::Mana:
        draw->PathLineTo(p(0, -19));
        draw->PathArcTo(p(0, 5), 14 * u, -0.62f, pi + 0.62f, 16);
        draw->PathFillConvex(color);
        draw->AddBezierQuadratic(p(-6, 0), p(-12, 10), p(0, 14), IM_COL32(19, 80, 133, 255), 2.5f * u);
        draw->AddLine(p(4, -5), p(4, 8), IM_COL32_WHITE, 2.5f * u);
        draw->AddLine(p(-1, 1), p(9, 1), IM_COL32_WHITE, 2.5f * u);
        break;
    case game::pings::Kind::Regroup:
        for (float x : {-12.0f, 12.0f}) {
            draw->AddCircleFilled(p(x, -4), 4.5f * u, color);
            draw->PathArcTo(p(x, 11), 7.5f * u, pi, 2 * pi, 10);
            draw->PathFillConvex(color);
        }
        draw->AddCircleFilled(p(0, -8), 6 * u, color);
        draw->PathArcTo(p(0, 12), 12 * u, pi, 2 * pi, 12);
        draw->PathFillConvex(ink);
        draw->PathArcTo(p(0, 12), 10 * u, pi, 2 * pi, 12);
        draw->PathLineTo(p(0, 16));
        draw->PathFillConvex(color);
        break;
    case game::pings::Kind::Camp:
        draw->AddTriangleFilled(p(0, -12), p(17, 15), p(-17, 15), color);
        draw->AddTriangleFilled(p(0, -1), p(8, 13), p(-8, 13), ink);
        draw->AddLine(p(-4, -17), p(5, -4), color, 3.5f * u);
        draw->AddLine(p(4, -17), p(-5, -4), color, 3.5f * u);
        draw->AddLine(p(-19, 14), p(19, 14), color, 3 * u);
        break;
    case game::pings::Kind::Clear:
        draw->AddLine(p(-13, -13), p(13, 13), color, 3 * u);
        draw->AddLine(p(13, -13), p(-13, 13), color, 3 * u);
        break;
    }
}

void wheel(ImDrawList *draw, ImVec2 center, float radius, int hovered, const char *caption) {
    const float r = radius;
    const float hub = 0.29f * r;
    draw->AddCircleFilled(center, r + 3, alpha(ink, 95));
    draw->AddCircleFilled(center, r, alpha(ink, 229));

    // Sector order follows the gesture hit test, starting with Danger at twelve o'clock.
    for (int i = 0; i < 6; ++i) {
        const game::pings::Kind kind = static_cast<game::pings::Kind>(i);
        const ImU32 color = tone(kind);
        const float angle = -pi / 2 + static_cast<float>(i) * pi / 3;
        const float a = angle - pi / 6;
        const float b = angle + pi / 6;
        const bool selected = i == hovered;
        const ImVec2 at = radial(center, r * 0.63f, angle);
        draw->PathLineTo(center);
        draw->PathArcTo(center, r * 0.95f, a, b, 12);
        draw->PathFillConvex(alpha(color, selected ? 75 : 18));
        draw->PathArcTo(center, r * 0.93f, a + 0.03f, b - 0.03f, 12);
        draw->PathStroke(color, selected ? 3.5f : 1.6f);
        draw->AddLine(radial(center, hub, a), radial(center, r * 0.97f, a), alpha(gold, 145));
        diamond(draw, radial(center, r * 0.96f, a), 2.5f, bronze);
        draw->AddCircleFilled(at, r * 0.26f, alpha(color, selected ? 32 : 10));
        icon(draw, kind, at, (selected ? 0.37f : 0.32f) * r);
    }
    draw->AddCircle(center, r, gold);
    draw->AddCircle(center, 0.97f * r, bronze);
    draw->AddCircleFilled(center, hub, ink);
    draw->AddCircle(center, hub, gold);
    draw->AddCircle(center, hub - 2, alpha(bronze, 145));
    draw->AddCircle(center, 0.36f * hub, gold);
    for (int i = 0; i < 4; ++i) {
        const float a = static_cast<float>(i) * pi / 2;
        draw->AddLine(radial(center, 0.24f * hub, a), radial(center, 0.49f * hub, a), gold, 1.4f);
    }
    diamond(draw, center, 0.13f * hub, gold);
    tag(draw, {center.x, center.y + r + 7}, caption, IM_COL32(255, 243, 216, 255), true);
}

void marker(ImDrawList *draw, ImVec2 tip, game::pings::Kind kind, float scale, bool last_known) {
    const ImU32 color = tone(kind);
    const ImVec2 c{tip.x, tip.y - 31 * scale};
    if (last_known) {
        diamond(draw, c, 20 * scale, alpha(ink, 145));
        icon(draw, kind, c, 17 * scale);
        tag(draw, {tip.x, tip.y - 52 * scale - ImGui::GetFontSize()}, "Last known", alpha(color, 204), false);
        return;
    }
    diamond(draw, c, 26 * scale, alpha(color, 55));
    diamond(draw, c, 23 * scale, ink);
    diamond(draw, c, 21 * scale, color);
    diamond(draw, c, 19 * scale, ink);
    diamond(draw, c, 18 * scale, alpha(color, 62));
    icon(draw, kind, c, 21 * scale);
    const ImVec2 arrow[] = {{tip.x - 7 * scale, tip.y - 5 * scale}, tip, {tip.x + 7 * scale, tip.y - 5 * scale}};
    draw->AddPolyline(arrow, 3, ink, 4 * scale);
    draw->AddPolyline(arrow, 3, color, 2 * scale);
    tag(draw, {tip.x, tip.y - 57 * scale - ImGui::GetFontSize() - 6}, label(kind), color, false);
}

} // namespace hailstone::app::ping_art
