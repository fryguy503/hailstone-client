#include "render/zone_liquid.h"

#include <cmath>
#include <map>
#include <string>
#include <utility>

#include "assets/ground_refine.h"
#include "assets/zone.h"

namespace hailstone::render {

std::vector<std::vector<std::uint8_t>> classic_liquid_triangles(const assets::Zone& zone) {
    std::vector<std::vector<std::uint8_t>> out(zone.terrain.size());
    if (zone.regions.empty()) return out;
    // The flags of each region, by number.
    std::vector<std::uint32_t> region_flags(zone.regions.region_count() + 1, 0u);
    for (std::uint32_t r = 1; r < region_flags.size(); ++r) region_flags[r] = zone.regions.info(r).flags;
    auto region_type = [&](const glm::vec3& p) {
        std::uint32_t r = zone.regions.region_at(p);
        return r < region_flags.size() ? static_cast<assets::RegionType>(region_flags[r] & 0xff)
                                       : assets::RegionType::Normal;
    };
    auto liquid_kind = [](assets::RegionType t) -> std::uint8_t {
        using T = assets::RegionType;
        if (t == T::Lava) return kLiquidLava;
        if (t == T::Water || t == T::Slime || t == T::FreezingWater || t == T::Water2 || t == T::Water3)
            return kLiquidWater;
        return 0;
    };
    // The plain materials, on passable triangles only: every classic water and lava surface is passable (WLD 0x10),
    // while ground lying just under a water region's top (a beach's sand at the waterline, a dock, the rock round a
    // lava pool) is solid and stays ground.
    auto classed = [&](const assets::Mesh& mesh, const assets::MeshPart& part) {
        if (part.solid || part.material >= mesh.materials.size()) return false;
        const auto& m = mesh.materials[part.material];
        return m.eqg_shader == assets::EqgShader::None && m.blend != assets::BlendMode::Masked &&
               m.blend != assets::BlendMode::Additive;
    };
    auto corners = [](const assets::Mesh& mesh, std::uint32_t first, glm::vec3 (&p)[3]) {
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t v = mesh.indices[first + static_cast<std::uint32_t>(k)];
            if (v >= mesh.vertices.size()) return false;
            p[k] = mesh.vertices[v].position;
            p[k].z = assets::drawn_height(mesh, p[k].z);
        }
        return true;
    };
    auto level = [](const glm::vec3 (&p)[3]) {
        const glm::vec3 n = glm::cross(p[1] - p[0], p[2] - p[0]);
        const float len = glm::length(n);
        return len > 1e-6f && std::abs(n.z) >= 0.8f * len;
    };
    // First by the regions: a level triangle with a liquid region just under it and not just over it.
    std::map<std::pair<std::string, long>, std::uint8_t> levels; // (material, height x 4) -> the liquid
    auto height = [](float z) { return std::lround(static_cast<double>(z) * 4.0); };
    for (std::size_t mi = 0; mi < zone.terrain.size(); ++mi) {
        const auto& mesh = zone.terrain[mi];
        out[mi].assign(mesh.indices.size() / 3, 0);
        for (const auto& part : mesh.parts) {
            if (!classed(mesh, part)) continue;
            for (std::uint32_t i = 0; i + 2 < part.index_count; i += 3) {
                glm::vec3 p[3];
                if (!corners(mesh, part.first_index + i, p) || !level(p)) continue;
                const glm::vec3 centre = (p[0] + p[1] + p[2]) / 3.0f;
                const std::uint8_t under = liquid_kind(region_type(centre - glm::vec3(0.0f, 0.0f, 1.5f)));
                if (!under || liquid_kind(region_type(centre + glm::vec3(0.0f, 0.0f, 1.5f))) == under) continue;
                out[mi][(part.first_index + i) / 3] = under;
                levels[{mesh.materials[part.material].name, height(centre.z)}] = under;
            }
        }
    }
    // Then past the regions: a liquid's surface runs on where a dry region cuts into it (a zone line's region over
    // the sea, as North Ro's "DR" line to Oasis along its shore, or the strip by a zone's edge). A level triangle the
    // regions leave out is the liquid's when one of the same material at the same height (within a quarter unit) is
    // and the region over it is not that liquid; else it would be drawn as plain opaque ground in the sea.
    for (std::size_t mi = 0; mi < zone.terrain.size() && !levels.empty(); ++mi) {
        const auto& mesh = zone.terrain[mi];
        for (const auto& part : mesh.parts) {
            if (!classed(mesh, part)) continue;
            for (std::uint32_t i = 0; i + 2 < part.index_count; i += 3) {
                auto& kind = out[mi][(part.first_index + i) / 3];
                glm::vec3 p[3];
                if (kind || !corners(mesh, part.first_index + i, p) || !level(p)) continue;
                const glm::vec3 centre = (p[0] + p[1] + p[2]) / 3.0f;
                auto it = levels.find({mesh.materials[part.material].name, height(centre.z)});
                if (it == levels.end()) continue;
                if (liquid_kind(region_type(centre + glm::vec3(0.0f, 0.0f, 1.5f))) == it->second) continue;
                kind = it->second;
            }
        }
    }
    return out;
}

} // namespace hailstone::render
