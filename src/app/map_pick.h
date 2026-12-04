#pragma once

// The maps' clicks on NPCs (the Options window's QoL tab: click to target, Shift + click to walk; docs/dev-ui.md
// "QoL tab"). The zone map and the minimap keep the screen place of each living NPC's mark they drew this frame
// (app/lua_ui_map.cpp), and a click picks the nearest within a few pixels; a click elsewhere is a place on the map,
// turned back into map units by the view's own mapping.

#include <cstdint>
#include <optional>
#include <span>

#include <glm/vec2.hpp>

namespace hailstone::app {

// A drawn mark: its spawn and its screen place.
struct MapPickMark {
    std::uint32_t spawn_id = 0;
    float x = 0.0f, y = 0.0f;
};

// The mark nearest (x, y) within `radius` screen pixels; of two as near, the lower spawn id (the order the marks were
// drawn in does not decide). nullopt when none is that near.
std::optional<std::uint32_t> pick_map_mark(std::span<const MapPickMark> marks, float x, float y, float radius);

// How a view puts map units on the screen: screen = centre + R(turn) * (map - map_centre) * k, R the turn by (sin, cos)
// (the minimap's rotation; the zone map is north up: sin 0, cos 1).
struct MapScreenMapping {
    glm::vec2 screen_centre{0.0f};
    glm::vec2 map_centre{0.0f};
    float k = 1.0f; // screen pixels per map unit
    float sin = 0.0f, cos = 1.0f;
};
glm::vec2 map_to_screen(const MapScreenMapping& m, glm::vec2 map);
// The inverse: the map point under a screen point (nullopt for a mapping with no scale).
std::optional<glm::vec2> screen_to_map(const MapScreenMapping& m, glm::vec2 screen);

} // namespace hailstone::app
