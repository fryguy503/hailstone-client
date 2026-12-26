#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "render/ground_levels.h"

#include "assets/model.h"

namespace hailstone::assets { struct Image; struct Zone; }

namespace hailstone::render {

assets::Image ground_contacts(const assets::Zone& zone);

// Empty for unsupported models. Each added vertex inherits the placement colour of its source.
struct ClassicCanopy {
    assets::Mesh mesh;
    std::vector<std::uint32_t> sources;
};
ClassicCanopy classic_canopy(const assets::Mesh& mesh);

struct ZoneGpuVertex {
    glm::vec3 position;
    glm::i16vec2 normal; // octahedral, R16G16_SNORM
    glm::vec2 uv;
    std::uint32_t color;
    glm::vec2 uv2;
    std::uint32_t color2;
    // Below: the calm distance beside SMAA lowers a w of -1 to -4 or less (render/far_reach.h).
    glm::vec4 light_or_sway{0, 0, 0, -1}; // w < 0 for light, detail bounds or motion node. A plant's flutter is nonnegative.
    std::uint32_t tangent = 0;

    void set_normal(glm::vec3 n);
    glm::vec3 unpack_normal() const;
    glm::vec4 sway() const { return light_or_sway.w < 0.0f ? glm::vec4(0.0f) : light_or_sway; }
};
static_assert(sizeof(ZoneGpuVertex) == 60);

// The same vertex as ZoneRenderer's buffers hold it, in two: what decides where a pixel is and whether it is there
// (the shadow maps and the depth pre-pass read no more), and what shades it.
struct ZonePlaceVertex {
    glm::vec3 position;
    glm::vec2 uv;
    glm::vec4 light_or_sway;
    ZonePlaceVertex() = default;
    explicit ZonePlaceVertex(const ZoneGpuVertex& v) : position(v.position), uv(v.uv), light_or_sway(v.light_or_sway) {}
};
struct ZoneShadeVertex {
    glm::i16vec2 normal;
    std::uint32_t color;
    glm::vec2 uv2;
    std::uint32_t color2;
    std::uint32_t tangent;
    ZoneShadeVertex() = default;
    explicit ZoneShadeVertex(const ZoneGpuVertex& v)
        : normal(v.normal), color(v.color), uv2(v.uv2), color2(v.color2), tangent(v.tangent) {}
};
static_assert(sizeof(ZonePlaceVertex) + sizeof(ZoneShadeVertex) == sizeof(ZoneGpuVertex));

// WLD terrain only. Keep the authored UVs for classic lighting.
bool repair_timber_uvs(std::vector<ZoneGpuVertex>& vertices, std::span<std::uint32_t> indices);

// Three classic West Karana willows stand above the terrain. Only their drawn roots change.
bool floating_willow(std::string_view zone, std::string_view actor, glm::vec3 origin);
void extend_willow_base(std::span<ZoneGpuVertex> vertices, float origin_z);

// For each vertex, the lowest-numbered vertex with the same bytes (itself when there is none before it). Bytes, so
// -0.0 and 0.0 stay two vertices and nothing on screen can change.
std::vector<std::uint32_t> first_equal_vertex(std::span<const ZoneGpuVertex> vertices);

// Reuse the local numbering across chunks. A chunk may reference a handful of vertices spread across the zone.
class ZoneVertexOrder {
public:
    explicit ZoneVertexOrder(std::size_t vertex_count);
    void optimize_opaque(std::span<std::uint32_t> indices);
    void optimize_fetch(std::vector<ZoneGpuVertex>& vertices, std::span<std::uint32_t> indices);

private:
    std::vector<unsigned int> remap_, local_, original_;
};

// optimize_opaque on each range of `indices`, on up to 4 threads. The ranges must not overlap; the result is that of
// one thread.
void optimize_opaque_ranges(std::span<std::uint32_t> indices, std::span<const IndexRange> ranges,
                            std::size_t vertex_count);

} // namespace hailstone::render
