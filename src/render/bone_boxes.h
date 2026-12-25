#pragma once

// The box round a skinned mesh in the pose it is drawn in, from a box per bone round the vertices that bone moves
// (docs/graphics.md, "Hidden characters"). It never leaves out a vertex: shaders/actor.vert puts each one inside the
// convex hull of its bones' boxes.

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "render/culling.h"

namespace hailstone::assets {
struct SkinnedVertex;
}

namespace hailstone::render {

struct BoneBox {
    std::uint16_t bone;
    glm::vec3 lo, hi;
};

// A box per bone round the vertices it moves. Empty when a vertex cannot be bounded that way: a weight below zero or
// not a number, or no weight at all.
std::vector<BoneBox> bone_boxes(std::span<const assets::SkinnedVertex> vertices);

// The world box round them all, each through its bone of `bones` (the final palette), grown by `margin` on every
// side. None without boxes, when a bone lies past the palette, or when the box is not finite.
std::optional<Box> posed_box(std::span<const BoneBox> boxes, std::span<const glm::mat4> bones, float margin);

} // namespace hailstone::render
