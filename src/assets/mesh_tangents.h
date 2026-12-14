#pragma once

// Mesh tangents (docs/graphics.md, "Mesh tangents"): the direction a mesh's texture's u runs across its surface at
// each vertex, for the normal maps. The game's meshes store none, so the renderers worked the frame out per pixel from
// the screen derivatives (lighting.glsl pack_normal), which shows the triangles, shimmers at grazing angles and is
// only as smooth as the triangle it is on. Hailstone's own; the original's bump mapping is not followed.
//
// - Each triangle's tangent and bitangent come from its positions and texture coordinates (Lengyel, "Computing
//   Tangent Space Basis Vectors for an Arbitrary Mesh"); its tangent counts at each corner by the corner's angle.
// - Corners are welded by position and texture coordinates, so a surface drawn as several meshes, or a vertex the
//   file repeats, shades as one smooth surface. Corners whose texture coordinates differ (a seam) are not welded.
// - Each vertex's tangent is made square to its own normal. Its w is the handedness, +1 or -1: the bitangent is
//   cross(normal, tangent) x w.
// - A vertex has no tangent (all four 0) where its triangles' texture coordinates are collapsed or where its
//   triangles disagree on the handedness (a mirrored texture's seam). The shaders take the per-pixel frame for any
//   triangle that touches such a vertex (its interpolated |w| falls under 1), as before.
//
// No vertices are added or split: the mesh's indices and every per-vertex table built over them stay as they are.

#include <cstdint>
#include <span>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::assets {

// One tangent per vertex (xyz, w the handedness; all 0: none) for the triangle list `indices` over the vertices'
// `positions`, `normals` and `uvs` (one each a vertex). Triangles naming a vertex past the end are skipped.
std::vector<glm::vec4> mesh_tangents(std::span<const glm::vec3> positions, std::span<const glm::vec3> normals,
                                     std::span<const glm::vec2> uvs, std::span<const std::uint32_t> indices);

// The same over several triangle lists into one vertex table (a zone's materials). An optional byte per vertex
// selects which tangents to write. All corners welded to a selected vertex still contribute in triangle order.
std::vector<glm::vec4> mesh_tangents(std::span<const glm::vec3> positions, std::span<const glm::vec3> normals,
                                     std::span<const glm::vec2> uvs,
                                     std::span<const std::span<const std::uint32_t>> index_lists,
                                     std::span<const std::uint8_t> selected = {});

// hailstone.ini display.mesh_tangents (on by default): off, mesh_tangents gives every vertex none and the shaders take
// the per-pixel frame everywhere, as before (to compare the two). Read as each mesh is built: a zone loaded after the
// change takes it.
void set_mesh_tangents_enabled(bool on);
bool mesh_tangents_enabled();

// A tangent as four signed bytes, x in the lowest (VK_FORMAT_R8G8B8A8_SNORM).
std::uint32_t pack_tangent(const glm::vec4& t);

} // namespace hailstone::assets
