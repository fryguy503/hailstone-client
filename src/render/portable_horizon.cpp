#include "render/portable_horizon.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <utility>

#include <glm/gtc/type_ptr.hpp>

#include "assets/texture_overrides.h"
#include "assets/zone.h"
#include "assets/zone_flora.h"
#include "core/latest_jobs.h"
#include "render/culling.h"
#include "render/horizon.h"
#include "render/horizon_scenery.h"
#include "render/material_state.h"
#include "render/renderer.h"
#include "render/tree_impostor.h"
#include "render/zone_liquid.h"

namespace hailstone::render {
namespace {

using Index = std::uint32_t;

struct Use {
    std::string name;
    float area = 0, uv_area = 0, level = 0, slope = 0, edge_level = 0, edge_slope = 0;
    std::vector<std::uint32_t> colors;
};

struct Survey {
    std::vector<HorizonTriangle> triangles;
    std::map<std::string, Use> ground, water;

    // ZoneRenderer::prepare favours the material at the edge, where the new ground meets the old.
    const Use* select(bool rock) const {
        const Use* best = nullptr;
        for (const auto& entry : ground) {
            const auto& use = entry.second;
            if (!(use.uv_area > 0) || (rock ? use.slope : use.level) <= 0.0f) continue;
            if (!best || (rock ? std::tie(use.edge_slope, use.slope) > std::tie(best->edge_slope, best->slope)
                               : std::tie(use.edge_level, use.level) > std::tie(best->edge_level, best->level)))
                best = &use;
        }
        return best;
    }
};

Survey survey(const assets::Zone& zone) {
    Survey out;
    const auto liquids = classic_liquid_triangles(zone);
    const auto lo = glm::vec2(zone.bounds_min), hi = glm::vec2(zone.bounds_max);
    const auto band = glm::max(glm::vec2(400.0f), (hi - lo) * 0.12f);
    for (std::size_t i = 0; i < zone.terrain.size(); ++i) {
        const auto& mesh = zone.terrain[i];
        for (const auto& part : mesh.parts) {
            if (part.material >= mesh.materials.size() || part.lod_near > 0 ||
                std::uint64_t{part.first_index} + part.index_count > mesh.indices.size()) continue;
            const auto& material = mesh.materials[part.material];
            if (!material_state(material).draw || material.effect.empty_overlay) continue;
            const auto indices = std::span(mesh.indices).subspan(part.first_index, part.index_count);
            for (std::size_t j = 0; j + 2 < indices.size(); j += 3) {
                const auto ia = indices[j], ib = indices[j + 1], ic = indices[j + 2];
                if (std::max({ia, ib, ic}) >= mesh.vertices.size()) continue;
                const auto& a = mesh.vertices[ia];
                const auto& b = mesh.vertices[ib];
                const auto& c = mesh.vertices[ic];
                const auto t = (part.first_index + j) / 3;
                const auto liquid = t < liquids[i].size() ? liquids[i][t] : 0;
                const bool water = liquid == kLiquidWater || material.eqg_shader == assets::EqgShader::Water;
                if (!water && !liquid && material.blend != assets::BlendMode::Opaque) continue;
                const auto n = glm::cross(b.position - a.position, c.position - a.position);
                const float area = glm::length(n);
                if (!std::isfinite(area) || area < 0.0001f) continue;
                out.triangles.push_back({a.position, b.position, c.position, water || liquid != 0});
                if (material.frames.empty() || liquid == kLiquidLava ||
                    (!water && (material.eqg_shader != assets::EqgShader::None || material.effect.slide != glm::vec4(0))))
                    continue;
                const auto u = b.uv - a.uv, v = c.uv - a.uv;
                const auto uv_area = std::abs(u.x * v.y - u.y * v.x);
                if (!std::isfinite(uv_area)) continue;
                const auto& name = material.frames.front();
                auto& use = (water ? out.water : out.ground)[name];
                if (use.name.empty()) use.name = name;
                use.area += area;
                use.uv_area += uv_area;
                const auto mid = glm::vec2(a.position + b.position + c.position) / 3.0f;
                const bool edge = glm::any(glm::lessThan(mid, lo + band)) || glm::any(glm::greaterThan(mid, hi - band));
                if (std::abs(n.z) >= kHorizonLevel * area) {
                    use.level += area;
                    if (edge) use.edge_level += area;
                    if (use.colors.size() < 4096) use.colors.insert(use.colors.end(), {a.color, b.color, c.color});
                } else {
                    use.slope += area;
                    if (edge) use.edge_slope += area;
                }
            }
        }
    }
    return out;
}

std::optional<assets::Image> texture(const assets::Zone& zone, const std::string& name, bool masked) {
    auto image = assets::decode_game_texture(name, zone.read_file(name),
        {.palette_index0_transparent = masked, .wld_bmp_rows = true, .reads_alpha = masked}, nullptr, zone.name);
    if (!image || image->mips.empty()) return std::nullopt;
    if (image->format != assets::PixelFormat::RGBA8) *image = assets::to_rgba8(*image);
    if (image->mips.empty() || image->mips.front().empty()) return std::nullopt;
    return image;
}

glm::vec4 median(const Use& use) {
    glm::vec4 value(1.0f);
    if (use.colors.empty()) return value;
    std::vector<unsigned> bytes(use.colors.size());
    const auto middle = bytes.begin() + static_cast<std::ptrdiff_t>(bytes.size() / 2);
    for (int c = 0; c < 4; ++c) {
        for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = (use.colors[i] >> (8 * c)) & 0xffu;
        std::nth_element(bytes.begin(), middle, bytes.end());
        value[c] = static_cast<float>(*middle) / 255.0f;
    }
    return value;
}

std::uint8_t channel(float c) {
    return static_cast<std::uint8_t>(std::clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f);
}

rhi::Vertex vertex(glm::vec3 pos, glm::vec2 uv, glm::vec3 normal, glm::vec4 tint) {
    return {pos.x, pos.y, pos.z, uv.x, uv.y, channel(tint.r), channel(tint.g), channel(tint.b), 255,
            normal.x, normal.y, normal.z, tint.w};
}

struct Batch {
    Box box;
    std::size_t material;
    Index first, count;
};

struct Material {
    assets::Image image;
    float kind;
};

struct Prepared {
    std::vector<rhi::Vertex> vertices, ridge_vertices;
    std::vector<Index> indices;
    std::vector<Batch> batches;
    std::vector<Material> materials;
    HorizonSkyline skyline;
    Index ridge_indices = 0;
};

// Keep nearby triangles together so the whole far side of a zone can be rejected at once.
struct Tiles {
    struct Tile {
        Box box;
        std::vector<Index> indices;
    };
    std::map<std::pair<int, int>, Tile> tiles;

    void add(const Prepared& out, Index a, Index b, Index c) {
        const auto& p = out.vertices[a];
        auto& tile = tiles[{static_cast<int>(std::floor(p.x / 2048.0f)), static_cast<int>(std::floor(p.y / 2048.0f))}];
        if (tile.indices.empty()) tile.box.min = tile.box.max = glm::vec3(p.x, p.y, p.z);
        for (const auto index : {a, b, c}) {
            const auto& v = out.vertices[index];
            const glm::vec3 point(v.x, v.y, v.z);
            tile.box.min = glm::min(tile.box.min, point);
            tile.box.max = glm::max(tile.box.max, point);
            tile.indices.push_back(index);
        }
    }

    void finish(Prepared& out, assets::Image image, float kind) const {
        if (tiles.empty()) return;
        for (const auto& entry : tiles) {
            const auto& tile = entry.second;
            out.batches.push_back({tile.box, out.materials.size(), static_cast<Index>(out.indices.size()),
                                   static_cast<Index>(tile.indices.size())});
            out.indices.insert(out.indices.end(), tile.indices.begin(), tile.indices.end());
        }
        out.materials.push_back({std::move(image), kind});
    }
};

void terrain(Prepared& out, const HorizonMesh& mesh, const Use& use, glm::vec4 tint, assets::Image image,
             bool split, bool rock, bool water) {
    const auto& indices = water ? mesh.water : mesh.ground;
    const float density = std::sqrt(use.uv_area / use.area);
    if (!std::isfinite(density)) return;
    constexpr auto unused = std::numeric_limits<Index>::max();
    std::vector<Index> remap(mesh.positions.size(), unused);
    Tiles tiles;
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        // One diffuse image per draw. Choose the dominant ground or rock layer per face.
        if (split && !mesh.splat.empty()) {
            const auto weight = mesh.splat[indices[i]].x + mesh.splat[indices[i + 1]].x + mesh.splat[indices[i + 2]].x;
            if ((weight >= 1.5f) != rock) continue;
        }
        std::array<Index, 3> triangle{};
        for (std::size_t k = 0; k < 3; ++k) {
            const auto index = indices[i + k];
            if (remap[index] == unused) {
                const auto& p = mesh.positions[index];
                auto color = tint;
                if (!water) color = glm::vec4(glm::vec3(tint) * mesh.shade[index], tint.w);
                remap[index] = static_cast<Index>(out.vertices.size());
                out.vertices.push_back(vertex(p, glm::vec2(p) * density, mesh.normals[index], color));
            }
            triangle[k] = remap[index];
        }
        tiles.add(out, triangle[0], triangle[1], triangle[2]);
    }
    tiles.finish(out, std::move(image), water ? 3.0f : 2.0f);
}

void trees(Prepared& out, const assets::Zone& zone, const HorizonField& field, const HorizonMesh& mesh) {
    // Match the zone renderer's tree selection and spacing. Each CPU-rendered picture
    // is used by every pair of crossed cards for that species.
    struct Species {
        const assets::Mesh* source = nullptr;
        std::vector<float> scales;
        float scale = 0, height = 0;
        std::optional<TreeImpostor> tree;
        Tiles tiles;
    };
    std::map<std::string, Species> models;
    for (const auto& p : zone.placements) {
        const auto it = zone.objects.find(p.actor);
        if (it == zone.objects.end()) continue;
        const auto [entry, fresh] = models.try_emplace(p.actor);
        auto& model = entry->second;
        if (fresh && assets::is_plant(p.actor, it->second)) model.source = &it->second;
        if (!model.source) continue;
        const float scale = glm::length(glm::vec3(p.transform[2]));
        if (std::isfinite(scale) && scale > 0) model.scales.push_back(scale);
    }
    std::vector<Species*> kinds;
    for (auto& item : models) {
        auto& m = item.second;
        if (m.scales.empty() || m.source->vertices.empty()) continue;
        const auto middle = m.scales.begin() + static_cast<std::ptrdiff_t>(m.scales.size() / 2);
        std::nth_element(m.scales.begin(), middle, m.scales.end());
        m.scale = *middle;
        const auto range = std::minmax_element(m.source->vertices.begin(), m.source->vertices.end(),
            [](const assets::Vertex& a, const assets::Vertex& b) { return a.position.z < b.position.z; });
        m.height = (range.second->position.z - range.first->position.z) * m.scale;
        if (std::isfinite(m.height) && m.height >= 20.0f) kinds.push_back(&m);
    }
    std::stable_sort(kinds.begin(), kinds.end(),
        [](const Species* a, const Species* b) { return a->scales.size() > b->scales.size(); });
    if (kinds.empty()) return;
    const auto* common = kinds.front();
    std::erase_if(kinds, [&](const Species* m) {
        return m->scales.size() * 4 < common->scales.size() || m->height > common->height * 2.0f;
    });
    if (kinds.size() > 3) kinds.resize(3);
    std::map<const assets::Material*, std::optional<assets::Image>> images;
    const auto lookup = [&](const assets::Material& material) -> const assets::Image* {
        if (material.frames.empty()) return nullptr;
        const auto [it, fresh] = images.try_emplace(&material);
        if (fresh) it->second = texture(zone, material.frames.front(), material.blend == assets::BlendMode::Masked);
        return it->second ? &*it->second : nullptr;
    };
    std::size_t total = 0;
    for (auto* m : kinds) {
        m->tree = tree_impostor(*m->source, lookup, m->source->name);
        if (m->tree) total += m->scales.size();
    }
    if (!total) return;
    std::erase_if(kinds, [](const Species* m) { return !m->tree; });
    const auto extent = field.land.hi - field.land.lo;
    const float spacing = std::sqrt(std::max(1.0f, extent.x * extent.y) / static_cast<float>(total));
    const float woods = std::clamp(spacing / 3.0f, 40.0f, 400.0f);
    const float open = std::clamp(spacing * 1.5f, woods, 1600.0f);
    for (const auto& spot : horizon_trees(field, mesh, woods, open)) {
        float selection = spot.pick * static_cast<float>(total);
        auto* chosen = kinds.back();
        for (auto* m : kinds) {
            selection -= static_cast<float>(m->scales.size());
            if (selection < 0) {
                chosen = m;
                break;
            }
        }
        const auto& tree = *chosen->tree;
        const glm::vec3 origin(glm::vec2(tree.lo + tree.hi) * 0.5f, tree.lo.z);
        const auto first = static_cast<Index>(out.vertices.size());
        const float c = std::cos(spot.yaw), s = std::sin(spot.yaw);
        for (const auto& v : tree.mesh.vertices) {
            const auto p = (v.position - origin) * (spot.scale * chosen->scale);
            const auto pos = spot.foot + glm::vec3(c * p.x - s * p.y, s * p.x + c * p.y, p.z);
            out.vertices.push_back(vertex(pos, v.uv, v.normal, glm::vec4(1.0f)));
        }
        const auto& indices = tree.mesh.indices;
        for (std::size_t i = 0; i + 2 < indices.size(); i += 3)
            chosen->tiles.add(out, first + indices[i], first + indices[i + 1], first + indices[i + 2]);
    }
    for (auto* m : kinds) m->tiles.finish(out, std::move(m->tree->image), 5.0f);
}

// atmosphere.frag's noise2 at z = 1. Sample the smaller outcrops on the
// worker as well as the 768 large features from horizon_skyline. Using the
// direction rather than the angle keeps the wrap at +X continuous.
float ridge_noise(glm::vec2 point) {
    auto hash = [](glm::vec2 cell) {
        auto p = glm::fract(glm::vec3(cell, 1.0f) * 0.1031f);
        p += glm::dot(p, glm::vec3(p.z, p.y, p.x) + 31.32f);
        return glm::fract((p.x + p.y) * p.z);
    };
    const auto i = glm::floor(point);
    const auto f = glm::fract(point);
    const auto u = f * f * (3.0f - 2.0f * f);
    return glm::mix(glm::mix(hash(i), hash(i + glm::vec2(1, 0)), u.x),
                    glm::mix(hash(i + glm::vec2(0, 1)), hash(i + 1.0f), u.x), u.y);
}

// Draw the far ring first, with lower contrast where more haze separates it from the eye.
std::vector<rhi::Vertex> ridges(const HorizonSkyline& sky) {
    constexpr std::size_t subdivisions = 4;
    const auto count = sky.samples.size() * subdivisions;
    std::vector<rhi::Vertex> vertices(count * 4);
    for (std::size_t i = 0; i < count; ++i) {
        const float angle = 2.0f * std::numbers::pi_v<float> * static_cast<float>(i) / static_cast<float>(count);
        const auto j = i / subdivisions;
        const auto sample = glm::mix(sky.samples[j], sky.samples[(j + 1) % sky.samples.size()],
                                     static_cast<float>(i % subdivisions) / static_cast<float>(subdivisions));
        const glm::vec2 dir(std::cos(angle), std::sin(angle));
        const auto p = dir * 65.0f;
        const float tooth = 0.009f * (ridge_noise(p * 2.7f) - 0.5f) + 0.004f * (ridge_noise(p * 6.9f) - 0.5f);
        for (int layer = 1; layer >= 0; --layer) {
            const float radius = sky.radius * static_cast<float>(1 + layer);
            const float z = sample[layer] > 0.0f ? std::max(0.0f, sample[layer] + tooth) : 0.0f;
            // ridgeColor uses the horizontal offset from the centre and the
            // relative elevation to shade each fragment on the cylinder.
            const glm::vec3 offset(dir * radius, 0.0f);
            const auto foot = sky.center + offset;
            const glm::vec4 tint(static_cast<float>(layer), 0.0f, 0.0f, sample.z);
            const auto base = 2 * (i + (layer == 1 ? 0 : count));
            vertices[base] = vertex(foot, {}, offset, tint);
            vertices[base + 1] = vertex(foot + glm::vec3(0, 0, z * radius), {}, glm::vec3(dir * radius, z), tint);
        }
    }
    return vertices;
}

Prepared prepare(const assets::Zone& zone, bool draw_trees) {
    Prepared out;
    if (horizon_open_below(zone.name) || zone.terrain.empty()) return out;
    const auto source = survey(zone);
    const auto* ground = source.select(false);
    if (!ground) return out;
    auto image = texture(zone, ground->name, false);
    if (!image) return out;
    const auto land = horizon_land(source.triangles, horizon_seed(zone.name));
    auto field = horizon_field(source.triangles, land);
    if (!field.valid()) return out;
    auto worn = horizon_terrain(field);
    if (worn.valid()) field.terrain = std::make_shared<const HorizonTerrain>(std::move(worn));
    auto mesh = horizon_mesh(field);
    if (mesh.empty()) return out;
    out.skyline = horizon_skyline(field, zone.name);
    out.ridge_vertices = ridges(out.skyline);
    const auto count = static_cast<Index>(out.ridge_vertices.size() / 4);
    for (Index base : {0u, 2 * count}) {
        for (Index i = 0; i < count; ++i) {
            const auto a = base + 2 * i, b = base + 2 * ((i + 1) % count);
            out.indices.insert(out.indices.end(), {a, b, b + 1, a, b + 1, a + 1});
        }
    }
    out.ridge_indices = static_cast<Index>(out.indices.size());

    const auto tint = median(*ground);
    const auto* rock = source.select(true);
    auto cliff = rock && rock != ground ? texture(zone, rock->name, false) : std::nullopt;
    terrain(out, mesh, *ground, tint, std::move(*image), cliff.has_value(), false, false);
    if (cliff) terrain(out, mesh, *rock, tint, std::move(*cliff), true, true, false);
    if (!source.water.empty() && !mesh.water.empty()) {
        const auto sea = std::max_element(source.water.begin(), source.water.end(),
            [](const auto& a, const auto& b) { return a.second.area < b.second.area; });
        if (auto surface = texture(zone, sea->first, false)) {
            join_horizon_water(field, source.triangles, mesh);
            terrain(out, mesh, sea->second, tint, std::move(*surface), false, false, true);
        }
    }
    if (draw_trees) trees(out, zone, field, mesh);
    return out;
}

} // namespace

struct PortableHorizon::Data {
    Data(Renderer& owner, const assets::Zone& zone, bool draw_trees) : renderer(owner) {
        job.submit(0, [&zone, draw_trees] { return prepare(zone, draw_trees); });
    }

    ~Data() {
        renderer.release(vertices);
        renderer.release(indices);
        renderer.release(ridge);
        for (const auto& material : materials) renderer.release(material.texture);
    }

    struct Uploaded {
        rhi::Texture texture;
        float kind;
    };
    Renderer& renderer;
    core::LatestJobs<int, Prepared> job{"horizon"};
    bool finished = false;
    std::vector<Batch> batches;
    std::vector<Uploaded> materials;
    rhi::Buffer vertices, indices, ridge;
    HorizonSkyline skyline;
    Index ridge_indices = 0;

    void poll() {
        if (finished) return;
        auto complete = job.take();
        if (complete.empty()) return;
        finished = true;
        job.stop();
        auto& result = complete.front().second;
        if (result.vertices.empty() || result.materials.empty()) return;
        vertices = renderer.vertices(result.vertices);
        indices = renderer.indices(result.indices);
        ridge = renderer.vertices(result.ridge_vertices);
        materials.reserve(result.materials.size());
        for (const auto& m : result.materials)
            materials.push_back({renderer.material_texture(m.image.width, m.image.height, m.image.mips.front()), m.kind});
        skyline = result.skyline;
        ridge_indices = result.ridge_indices;
        batches = std::move(result.batches);
    }
};

PortableHorizon::PortableHorizon(Renderer& renderer, const assets::Zone& zone, bool draw_trees)
    : data_(std::make_unique<Data>(renderer, zone, draw_trees)) {}
PortableHorizon::~PortableHorizon() = default;

void PortableHorizon::wait_idle() { data_->job.wait_idle(); }

const HorizonSkyline* PortableHorizon::skyline() const {
    return data_->batches.empty() ? nullptr : &data_->skyline;
}

void PortableHorizon::append(std::vector<rhi::Draw>& draws, const glm::mat4& vp, const glm::vec3& eye,
                             float haze_length, float storm) {
    auto& d = *data_;
    d.poll();
    if (d.batches.empty()) return;
    auto emit = [&](rhi::Buffer vertices, rhi::Texture texture, Index first, Index count, float kind,
                    const glm::mat4& matrix) {
        auto& draw = draws.emplace_back();
        draw.vertices = vertices;
        draw.indices = d.indices;
        draw.texture = texture;
        draw.first_index = first;
        draw.index_count = count;
        draw.blend = kind == 5.0f ? rhi::Blend::Cutout : rhi::Blend::Opaque;
        draw.light[15] = kind;
        std::copy_n(glm::value_ptr(matrix), 16, draw.transform);
    };

    if (horizon_visibility(d.skyline, eye, haze_length, storm) > 0.0f) {
        // Give each range its own plane just inside the sky. At exactly z=w
        // interpolation can clip alternating mountain faces against the sky.
        const auto range = d.ridge_indices / 2;
        for (Index layer = 0; layer < 2; ++layer) {
            const float depth = layer == 0 ? 0.999998f : 0.999995f;
            auto projection = vp;
            for (int i = 0; i < 4; ++i) projection[i][2] = projection[i][3] * depth;
            emit(d.ridge, d.materials.front().texture, layer * range, range, 13.0f, projection);
        }
    }
    const auto volume = frustum_from(vp);
    const auto first = draws.size();
    for (const auto& batch : d.batches) {
        if (!box_in_frustum(volume, batch.box)) continue;
        const auto& m = d.materials[batch.material];
        if (draws.size() > first && draws.back().texture.id == m.texture.id &&
            draws.back().first_index + draws.back().index_count == batch.first) {
            draws.back().index_count += batch.count;
        } else {
            emit(d.vertices, m.texture, batch.first, batch.count, m.kind, vp);
        }
    }
}

} // namespace hailstone::render
