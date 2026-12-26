#pragma once

#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

#include "render/zone_geometry.h"

namespace hailstone::assets { struct Zone; }

namespace hailstone::render {

// The zone's terrain and placed objects about its hanging cloths, without the cloths themselves: how far each may swing
// and how much open air it has. For the zone's build; the square round them all is kept, kClothSight past the outermost.
class ClothSurroundings {
public:
    explicit ClothSurroundings(const assets::Zone& zone);

    // The room of a cloth placed by `transform`: on each side the nearest thing any point of it could swing into, less a
    // fifth. `open` from how many of the rays level and upwards from its middle meet nothing within kClothSight: a
    // quarter counts as open air, as a wall behind and an eave over it take most of the others.
    ClothRoom room(const FlagCloth& flag, const glm::mat4& transform) const;

    // How far from `from` along `direction` (unit length) the first triangle is, or `reach`.
    float hit(const glm::vec3& from, const glm::vec3& direction, float reach) const;

private:
    void keep(std::vector<glm::vec3>& triangles); // those near a cloth; empties the list

    glm::vec2 low_{0.0f};
    float cell_ = 32.0f;
    glm::ivec2 cells_{0};
    std::vector<glm::vec3> corners_;    // three a triangle
    std::vector<std::uint32_t> starts_; // per cell, and one more: where its triangles start in `list_`
    std::vector<std::uint32_t> list_;
};
inline constexpr float kClothSight = 200.0f;

} // namespace hailstone::render
