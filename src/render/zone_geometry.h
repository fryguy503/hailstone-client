#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::render {

struct ZoneGpuVertex {
    glm::vec3 position;
    glm::i16vec2 normal; // octahedral, R16G16_SNORM
    glm::vec2 uv;
    std::uint32_t color;
    glm::vec2 uv2;
    std::uint32_t color2;
    glm::vec4 light_or_sway{0, 0, 0, -1}; // w < 0 for light, detail bounds or motion node. A plant's flutter is nonnegative.
    std::uint32_t tangent = 0;

    void set_normal(glm::vec3 n);
    glm::vec3 unpack_normal() const;
    glm::vec4 sway() const { return light_or_sway.w < 0.0f ? glm::vec4(0.0f) : light_or_sway; }
};
static_assert(sizeof(ZoneGpuVertex) == 60);

// Three classic West Karana willows stand above the terrain. Only their drawn roots change.
bool floating_willow(std::string_view zone, std::string_view actor, glm::vec3 origin);
void extend_willow_base(std::span<ZoneGpuVertex> vertices, float origin_z);

// Reuse the local numbering across chunks. A chunk may reference a handful of vertices spread across the zone.
class ZoneVertexOrder {
public:
    explicit ZoneVertexOrder(std::size_t vertex_count);
    void optimize_opaque(std::span<std::uint32_t> indices);
    void optimize_fetch(std::vector<ZoneGpuVertex>& vertices, std::span<std::uint32_t> indices);

private:
    std::vector<unsigned int> remap_, local_, original_;
};

} // namespace hailstone::render
