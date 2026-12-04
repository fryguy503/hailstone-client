#include "app/map_pick.h"

#include <cmath>

namespace hailstone::app {

std::optional<std::uint32_t> pick_map_mark(std::span<const MapPickMark> marks, float x, float y, float radius) {
    std::optional<std::uint32_t> best;
    float best_d = radius;
    for (const auto& m : marks) {
        const float d = std::hypot(m.x - x, m.y - y);
        if (!std::isfinite(d) || d > radius) continue;
        if (!best || d < best_d || (d == best_d && m.spawn_id < *best)) {
            best = m.spawn_id;
            best_d = d;
        }
    }
    return best;
}

glm::vec2 map_to_screen(const MapScreenMapping& m, glm::vec2 map) {
    const glm::vec2 d = (map - m.map_centre) * m.k;
    return m.screen_centre + glm::vec2(d.x * m.cos - d.y * m.sin, d.x * m.sin + d.y * m.cos);
}

std::optional<glm::vec2> screen_to_map(const MapScreenMapping& m, glm::vec2 screen) {
    if (!(m.k > 0.0f) || !std::isfinite(m.k)) return std::nullopt;
    const glm::vec2 d = screen - m.screen_centre;
    // R is a rotation: its inverse is its transpose.
    const glm::vec2 back(d.x * m.cos + d.y * m.sin, -d.x * m.sin + d.y * m.cos);
    const glm::vec2 map = m.map_centre + back / m.k;
    if (!std::isfinite(map.x) || !std::isfinite(map.y)) return std::nullopt;
    return map;
}

} // namespace hailstone::app
