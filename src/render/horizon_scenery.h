#pragma once

#include "render/horizon.h"

namespace hailstone::render {

// Geometry and material masks for the generated land only. Built at zone load, never sent to collision or picking.
enum class Landscape { Local, Plains, Alpine, Snow, Desert, Forest, City, Volcanic };
Landscape horizon_landscape(std::string_view zone);

// Move only the generated sea to meet straight edges of the zone's own water between grid lines.
void join_horizon_water(const HorizonField& field, std::span<const HorizonTriangle> triangles, HorizonMesh& mesh);

struct HorizonFace {
    glm::vec3 a, b, c;
    glm::vec3 color; // sRGB, negative red takes the land's rock texture
    // zone.vert: w = -1 static, -2 a ship (xy travel, z phase), -3 mill sails (xyz hub).
    glm::vec4 motion;
};

struct HorizonScenery {
    // Stream, spray, snow and scree per land vertex, interpolated across the actual terrain triangles.
    std::vector<glm::vec4> surface;
    std::vector<HorizonFace> faces;
    std::vector<glm::vec2> clearings;
    std::size_t ships = 0, rocks = 0;
    bool clear_of_trees(const HorizonField& field, glm::vec2 p) const;
};

HorizonScenery horizon_scenery(const HorizonField& field, const HorizonMesh& mesh, Landscape style, bool draw_sea);

} // namespace hailstone::render
