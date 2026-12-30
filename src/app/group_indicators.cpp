#include "app/group_indicators.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <exception>
#include <optional>
#include <tuple>

#include <imgui_internal.h>

#include "app/group_indicator_options.h"
#include "app/lua_ui.h"
#include "core/ascii_case.h"
#include "game/server_ext.h"
#include "game/targeting.h"
#include "mq/map_filter.h"
#include "net/game_connection.h"
#include "ui/text_floor.h"

namespace hailstone::app {
namespace {

// Use the same body samples as targeting. An actor hidden by terrain or a nameplate setting is still
// inside the camera frame. Never mirror a rear bearing by dividing by a negative clip.w.
std::optional<GroupIndicator> project(const game::Spawn& s, const glm::mat4& vp, glm::vec3 feet,
                                      std::string_view name, int key) {
    const auto pos = s.display_valid ? s.display_position : s.position;
    const auto offset = pos - glm::vec3(0, 0, s.heights.avatar_height) - feet;
    const float range = glm::length(offset);
    const auto clip = vp * glm::vec4(pos, 1.0f);
    if (!std::isfinite(range) || !std::isfinite(clip.x) || !std::isfinite(clip.y) ||
        !std::isfinite(clip.w) || !std::isfinite(clip.z)) return {};
    if (game::npc_in_target_view(s, &vp, {})) return {};
    // Distance clipping alone does not mean the player should turn.
    if (clip.w > 0 && std::abs(clip.x) <= clip.w && std::abs(clip.y) <= clip.w) return {};

    // The first two projection rows carry the perspective scale. Undo it to get directions in the
    // camera plane. Behind us, use depth instead of screen Y so straight back points to the bottom.
    const auto axis = [&](int i) { return glm::length(glm::vec3(vp[0][i], vp[1][i], vp[2][i])); };
    const bool rear = clip.w < 0;
    const glm::vec2 v{clip.x / axis(0), rear ? -clip.w : -clip.y / axis(1)};
    const float length = glm::length(v);
    if (!std::isfinite(length) || length < 0.001f) return {};
    const int hp = s.hp_known && s.hp_percent <= 100 ? s.hp_percent : -1;
    return GroupIndicator{name, key, v / length, offset.z, rear, range, hp};
}

} // namespace

GroupIndicators group_indicators(const UiHost& host, const glm::mat4& view_proj, glm::vec3 feet,
                                 std::uint32_t hidden, const std::unordered_set<std::uint32_t>& invisible,
                                 const GroupIndicatorOptions& options, game::Spawn& snapshot) {
    const auto& pins = host.group_indicator_pins;
    const bool all_members = options.all;
    const auto vanilla = [&] { return host.map_filters && host.map_filters->vanilla_mode(); };
    if (!host.in_game || !host.conn || (!all_members && pins.empty()) || vanilla()) return {};
    const auto& c = *host.conn;
    if (!c.in_zone_before_exit() || c.zone_change_pending() || !c.group().active || !c.world().player()) return {};
    const auto context = c.interaction_context();
    const auto current = [&] {
        return host.in_game && host.conn == &c && !c.zone_change_pending() && c.interaction_context() == context;
    };
    const auto visible_member = [&](const game::GroupMember& member) -> const game::Spawn* {
        if (member.name.empty() || member.offline || (!all_members && !pins.pinned(member.name))) return nullptr;
        const auto* s = c.group_member_spawn(member);
        // A stationary actor can be animation-stalled while its in-zone position is still valid.
        if (!s || s->id == c.world().player_id || s->is_corpse || s->linkdead ||
            s->id == hidden || invisible.contains(s->id) || ((s->is_npc || member.merc) && !s->mercenary))
            return nullptr;
        return s;
    };

    // The map's MARKER permission also governs these bearings. A hook can replace a spawn, the roster,
    // or even another provider. Keep only actor handles across calls, then read all positions at once.
    std::array<std::optional<net::GameConnection::ActorRef>, game::kGroupSlots> allowed{};
    bool hooks = false;
    try {
        hooks = c.server_ext().map_hooks(c);
        if (!current()) return {};
        if (hooks) {
            const auto source = [&] {
                const auto policy = c.server_ext().map_policy(c);
                const auto life = current() ? c.server_ext().lifecycle_revision(c) : 0;
                return std::tuple{policy.revision, policy.flags, life};
            };
            std::optional<decltype(source())> before;
            for (std::size_t i = 0; i < allowed.size(); ++i) {
                const auto* s = visible_member(c.group().slots[i]);
                if (!s) continue;
                // Don't copy an actor or run provider policy for a mark we cannot draw.
                const auto candidate = project(*s, view_proj, feet, {}, 0);
                if (!candidate || options.alpha(candidate->range) <= 0) continue;
                if (!before) {
                    before = source();
                    if (!current()) return {};
                    s = visible_member(c.group().slots[i]); // policy callbacks may have changed the world
                    if (!s) continue;
                }
                const auto actor = c.captureActorRef(s->id);
                if (!actor) continue;
                // A provider may erase the actor before the next provider reads it. Keep a fresh
                // snapshot, reusing its strings and vectors, and never cache a visibility decision.
                snapshot = *s;
                if (c.server_ext().map_visible(c, snapshot, 0)) allowed[i] = actor;
                if (!current()) return {};
            }
            if (!before || source() != *before || !current() || vanilla()) return {};
        }
    } catch (const std::exception&) {
        return {}; // A failed provider must never reveal the marker.
    }
    GroupIndicators out;
    const auto* me = c.world().player();
    if (!me || !c.group().active) return {};
    int key = 1;
    for (std::size_t i = 0; i < allowed.size(); ++i) {
        const auto& member = c.group().slots[i];
        if (member.name.empty() || iequals(member.name, me->name)) continue;
        if (++key > game::kGroupSlots) break;
        const auto* s = visible_member(member);
        if (!s || (hooks && (!allowed[i] || allowed[i]->id != s->id || !c.matches(*allowed[i])))) continue;
        if (const auto mark = project(*s, view_proj, feet, member.name, key)) out.members[out.count++] = *mark;
    }
    return out;
}

namespace {

// Moving an indicator to another edge changes its anchor only. Its arrow always points at the
// actual bearing. Fixed edges use the component along the edge even for a parallel bearing.
struct Edge {
    int axis; // 0 for left / right, 1 for top / bottom
    bool high;
    float along; // -1 to +1 from the centre, before avoiding HUD windows
};

Edge indicator_edge(int placement, glm::vec2 d, ImVec4 view) {
    using O = GroupIndicatorOptions;
    switch (placement) {
    case O::Sides: return {0, d.x >= 0, d.y};
    case O::TopBottom: return {1, d.y >= 0, d.x};
    case O::Left: return {0, false, d.y};
    case O::Right: return {0, true, d.y};
    case O::Top: return {1, false, d.x};
    case O::Bottom: return {1, true, d.x};
    default:
        // Intersect the ray from the centre with the first boundary of the 3D view.
        if (std::abs(d.x) * view.w >= std::abs(d.y) * view.z)
            return {0, d.x > 0, (d.y * view.z) / (std::abs(d.x) * view.w)};
        return {1, d.y > 0, (d.x * view.w) / (std::abs(d.y) * view.z)};
    }
}

// Read the last HUD paint, including when the UI is cached. Ignore the full-screen input and overlay
// surfaces. These rectangles are transient, so dragging a window or resizing /viewport takes effect at once.
struct Room {
    static constexpr std::size_t max_windows = 64;
    std::array<ImRect, max_windows + game::kGroupSlots> used;
    std::size_t count = 0;
    ImRect area;
    float gap;

    Room(ImVec4 view, float pad, float spacing)
        : area(view.x + pad, view.y + pad, view.x + view.z - pad, view.y + view.w - pad), gap(spacing) {
        for (const auto* window : ImGui::GetCurrentContext()->Windows) {
            if (!window->Active || window->Hidden || window->IsFallbackWindow ||
                (window->Flags & ImGuiWindowFlags_ChildWindow)) continue;
            ImRect r = window->OuterRectClipped;
            if (!r.Overlaps(area) || r.Contains(area)) continue;
            used[count++] = r;
            if (count == max_windows) break;
        }
    }

    // Slide the label along its own edge before moving it inside a HUD panel. Consider only the
    // boundaries of obstacles, independent of resolution. A pin must not push another off screen.
    std::optional<ImRect> place(ImVec2 size, Edge anchor, bool fixed_edge) {
        if (size.x > area.GetWidth() || size.y > area.GetHeight()) return {};
        const int across = anchor.axis;
        const int along = 1 - across;
        const bool high = anchor.high;
        const float edge = high ? area.Max[across] - size[across] : area.Min[across];
        const float mid = area.GetCenter()[along] + anchor.along * area.GetSize()[along] * 0.5f;
        const float start = std::clamp(mid - size[along] * 0.5f, area.Min[along], area.Max[along] - size[along]);
        float best = FLT_MAX;
        std::optional<ImRect> result;
        float depth = edge;
        for (int row = 0; row < 3; ++row) {
            if (depth < area.Min[across] || depth + size[across] > area.Max[across] + 0.01f) break;
            float next = high ? -FLT_MAX : FLT_MAX;
            for (int sign : {-1, 1}) {
                ImVec2 p;
                p[along] = start;
                p[across] = depth;
                for (std::size_t step = 0; step <= count; ++step) {
                    if (p[along] < area.Min[along] || p[along] + size[along] > area.Max[along] + 0.01f) break;
                    const float cost = std::abs(p[along] - start) + std::abs(depth - edge) * 1.25f;
                    if (cost >= best) break;
                    ImRect box(p, {p.x + size.x, p.y + size.y});
                    bool blocked = false;
                    for (std::size_t i = 0; i < count; ++i) {
                        auto r = used[i];
                        r.Expand(gap - 0.5f);
                        if (!r.Overlaps(box)) continue;
                        next = high ? std::max(next, r.Min[across] - size[across] - 0.5f)
                                    : std::min(next, r.Max[across] + 0.5f);
                        p[along] = sign < 0 ? r.Min[along] - size[along] - 0.5f : r.Max[along] + 0.5f;
                        blocked = true;
                        break;
                    }
                    if (!blocked) {
                        result = box;
                        best = cost;
                        break;
                    }
                }
            }
            // A chosen edge takes priority over proximity to the projected position. In automatic
            // mode a small step inward can keep the label much closer to its bearing.
            if (best == 0 || (fixed_edge && result)) break;
            depth = next;
        }
        if (result) used[count++] = *result;
        return result;
    }
};

ImU32 tint(int rgb, float alpha, int opacity = 255) {
    const int a = static_cast<int>(static_cast<float>(opacity) * alpha + 0.5f);
    return IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, a);
}

void arrow(ImDrawList& list, ImVec2 center, glm::vec2 direction, float scale, ImU32 color,
           int shape, float alpha) {
    const auto point = [&](float x, float y) {
        return ImVec2(center.x + (x * direction.x - y * direction.y) * scale,
                      center.y + (x * direction.y + y * direction.x) * scale);
    };
    const auto tip = point(13, 0), a = point(-11, -12), b = point(-11, 12), notch = point(-6, 0);
    const auto border = tint(0x08111c, alpha, 245);
    if (shape == GroupIndicatorOptions::Chevron) {
        const ImVec2 path[] = {point(-7, -10), point(6, 0), point(-7, 10)};
        list.AddPolyline(path, 3, border, 9 * scale, ImDrawFlags_None);
        list.AddPolyline(path, 3, color, 5 * scale, ImDrawFlags_None);
    } else if (shape == GroupIndicatorOptions::Triangle) {
        const ImVec2 path[] = {tip, b, a};
        list.AddPolyline(path, 3, border, 4 * scale, ImDrawFlags_Closed);
        list.AddTriangleFilled(tip, b, a, color);
    } else {
        const ImVec2 outline[] = {tip, a, notch, b};
        list.AddPolyline(outline, 4, border, 4 * scale, ImDrawFlags_Closed);
        list.AddTriangleFilled(tip, notch, a, color);
        list.AddTriangleFilled(tip, b, notch, color);
        list.AddTriangleFilled(tip, notch, a, tint(0xffffff, alpha, 70));
    }
}

// Bounded stack strings: the live overlay can be drawn even on frames that reuse the cached HUD.
struct Label {
    char title[96]{};
    char elevation[64]{};
    char stats[80]{};

    Label(const GroupIndicator& mark, const GroupIndicatorOptions& options, bool level) {
        if (options.elevation) {
            const bool up = mark.elevation > 0;
            if (level) std::snprintf(elevation, sizeof(elevation), "Level");
            else if (options.numbers)
                std::snprintf(elevation, sizeof(elevation), "%.0f %s", std::max(1.0f, std::abs(mark.elevation)),
                              up ? "above" : "below");
            else std::snprintf(elevation, sizeof(elevation), "%s", up ? "Above" : "Below");
        }
        const bool hp = options.health && mark.hp >= 0;
        if (options.distance && hp)
            std::snprintf(stats, sizeof(stats), "%.0f units \xc2\xb7 %d%% HP", mark.range, mark.hp);
        else if (options.distance) std::snprintf(stats, sizeof(stats), "%.0f units", mark.range);
        else if (hp) std::snprintf(stats, sizeof(stats), "%d%% HP", mark.hp);
    }

    void set_title(const GroupIndicator& mark, const GroupIndicatorOptions& options, bool compact) {
        const bool rear = options.rear && mark.behind;
        const char* suffix = rear ? " \xc2\xb7 Behind" : "";
        if (!options.name) std::snprintf(title, sizeof(title), "%s", rear ? "Behind" : "");
        else if (compact) std::snprintf(title, sizeof(title), "F%d%s", mark.key, suffix);
        else std::snprintf(title, sizeof(title), "%.*s%s", static_cast<int>(mark.name.size()), mark.name.data(), suffix);
    }
};

void height_symbol(ImDrawList& list, float x, float cy, float scale, ImU32 color, bool level, bool above) {
    for (float sign : {-1.0f, 1.0f}) {
        const float a = (level ? sign : above ? 1.0f : -1.0f) * 2 * scale;
        if (level) list.AddLine({x, cy + a}, {x + 10 * scale, cy + a}, color, 2 * scale);
        else list.AddLine({x + (5 + sign * 5) * scale, cy + a}, {x + 5 * scale, cy - a}, color, 2.5f * scale);
    }
}

} // namespace

void paint_group_indicators(ImDrawList& list, const GroupIndicators& group, const GroupIndicatorOptions& options,
                            ImVec4 viewport, float scale) {
    if (!options.enabled || !group.count || scale <= 0 || viewport.z <= 0 || viewport.w <= 0) return;
    Room room(viewport, static_cast<float>(options.inset) * scale, 7 * scale);
    scale *= static_cast<float>(options.size) * 0.01f;
    const float text_scale = scale * ui::text_scale();
    const float title_size = ui::floor_text_px(17 * text_scale, ui::text_floor_px());
    const float line_size = ui::floor_text_px(14 * text_scale, ui::text_floor_px());
    ImFont* font = ImGui::GetFont();
    const auto width = [&](float size, const char* text) {
        return *text ? font->CalcTextSizeA(size, FLT_MAX, 0, text).x : 0.0f;
    };
    const float pointer = 36 * scale;
    list.PushClipRect({viewport.x, viewport.y}, {viewport.x + viewport.z, viewport.y + viewport.w}, true);
    for (std::size_t i = 0; i < group.count; ++i) {
        const auto& mark = group.members[i];
        const float alpha = options.alpha(mark.range);
        if (alpha <= 0 || mark.direction == glm::vec2{}) continue;
        const Edge edge = indicator_edge(options.placement, mark.direction, viewport);
        const bool side = edge.axis == 0;
        const bool level = std::abs(mark.elevation) <= static_cast<float>(options.height);
        const bool above = mark.elevation > 0;
        const auto color = tint(level ? options.color_level : above ? options.color_above : options.color_below, alpha);
        const auto ink = tint(options.color_text, alpha);
        Label label(mark, options, level);
        const float icon = options.elevation ? 16 * scale : 0;
        const float detail_width = width(line_size, label.elevation) + icon;
        const float stats_width = width(line_size, label.stats);
        const int lines = (detail_width > 0 ? 1 : 0) + (stats_width > 0 ? 1 : 0);
        float title_width = 0;
        std::optional<ImRect> box;
        bool compact = options.compact || mark.name.size() > 64;
        for (;;) {
            label.set_title(mark, options, compact);
            title_width = width(title_size, label.title);
            const bool too_wide = title_width > std::min(195 * scale, viewport.z * 0.28f);
            if (!options.name || compact || !too_wide) {
                ImVec2 size{};
                if (title_width > 0 || lines > 0) {
                    size.x = std::max({title_width, detail_width, stats_width}) + 20 * scale;
                    size.y = 12 * scale + (title_width > 0 ? title_size : 0) +
                             static_cast<float>(lines) * (line_size + 2 * scale);
                }
                size[edge.axis] += pointer;
                size[1 - edge.axis] = std::max(pointer, size[1 - edge.axis]);
                box = room.place(size, edge, options.placement != GroupIndicatorOptions::Automatic);
            }
            if (box || !options.name || compact) break;
            compact = true;
        }
        if (!box) continue;
        auto center = box->GetCenter();
        if (edge.high) {
            center[edge.axis] = box->Max[edge.axis] - pointer * 0.5f;
            box->Max[edge.axis] -= pointer;
        } else {
            center[edge.axis] = box->Min[edge.axis] + pointer * 0.5f;
            box->Min[edge.axis] += pointer;
        }
        arrow(list, center, mark.direction, scale, color, options.shape, alpha);
        if (title_width == 0 && lines == 0) continue;
        if (options.background) {
            list.AddRectFilled(box->Min, box->Max, tint(options.color_panel, alpha, 235), 6 * scale);
            list.AddRect(box->Min, box->Max, tint(0xb1cdf4, alpha, 84), 6 * scale);
        }
        const auto left = [&](float w) {
            if (!side) return box->GetCenter().x - w * 0.5f;
            return edge.high ? box->Max.x - 10 * scale - w : box->Min.x + 10 * scale;
        };
        float y = box->Min.y + 6 * scale;
        const auto row = [&](const char* text, float x, float size, ImU32 rgb) {
            if (!options.background)
                list.AddText(font, size, {x + scale, y + scale}, tint(0, alpha, 225), text);
            list.AddText(font, size, {x, y}, rgb, text);
            y += size + 2 * scale;
        };
        if (title_width > 0) row(label.title, left(title_width), title_size, ink);
        if (detail_width > 0) {
            const float x = left(detail_width);
            height_symbol(list, x, y + line_size * 0.5f, scale, color, level, above);
            row(label.elevation, x + icon, line_size, color);
        }
        if (stats_width > 0) row(label.stats, left(stats_width), line_size, ink);
    }
    list.PopClipRect();
}

} // namespace hailstone::app
