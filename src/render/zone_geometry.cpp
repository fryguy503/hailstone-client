#include "render/zone_geometry.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>

#include <meshoptimizer.h>

#include "assets/cloth_sheet.h"
#include "assets/texture.h"
#include "assets/zone.h"
#include "core/ascii_case.h"
#include "core/worker_pool.h"

namespace hailstone::render {
namespace {
constexpr auto kUnused = std::numeric_limits<unsigned int>::max();
// first_equal_vertex: a share takes the hashes' top bits, a table slot the low ones.
constexpr unsigned kWeldShareBits = 2, kWeldShares = 1u << kWeldShareBits;
constexpr std::size_t kWeldGrain = 1u << 16;
// optimize_opaque_ranges: each thread holds a remap of 4 bytes a vertex, 68 MB on 17 million.
constexpr unsigned kOrderThreads = 4;

std::uint32_t vertex_hash(const ZoneGpuVertex& vertex) {
    std::array<std::uint32_t, sizeof(ZoneGpuVertex) / sizeof(std::uint32_t)> words{};
    std::memcpy(words.data(), &vertex, sizeof(vertex));
    std::uint32_t hash = 0x811c9dc5u; // FNV-1a a word at a time, then murmur3's finish to spread every bit
    for (const std::uint32_t word : words) {
        hash = (hash ^ word) * 0x01000193u;
        hash ^= hash >> 15; // a multiply only carries upwards: two flipped signs would cancel
    }
    hash = (hash ^ (hash >> 16)) * 0x85ebca6bu;
    hash = (hash ^ (hash >> 13)) * 0xc2b2ae35u;
    return hash ^ (hash >> 16);
}

// first_equal_vertex for the vertices of one share: an open-addressed table of the first of each, filled from the
// front, so the one kept is the lowest.
void weld_share(std::span<const ZoneGpuVertex> vertices, std::span<const std::uint32_t> hashes, std::uint32_t share,
                std::span<std::uint32_t> result) {
    const auto mine = [&](std::size_t i) { return hashes[i] >> (32 - kWeldShareBits) == share; };
    std::size_t count = 0;
    for (std::size_t i = 0; i < hashes.size(); ++i) count += mine(i);
    std::vector<std::uint32_t> table(std::bit_ceil(count * 2 + 1), kUnused); // at most half full
    const std::size_t mask = table.size() - 1;
    for (std::size_t i = 0; i < hashes.size(); ++i) {
        if (!mine(i)) continue;
        std::size_t slot = hashes[i] & mask;
        while (table[slot] != kUnused && std::memcmp(&vertices[table[slot]], &vertices[i], sizeof(ZoneGpuVertex)) != 0)
            slot = (slot + 1) & mask;
        if (table[slot] == kUnused) table[slot] = static_cast<std::uint32_t>(i);
        result[i] = table[slot];
    }
}
} // namespace

// Kelethin's rail sides repeat the top UV at the bottom. Only replace a
// rail side or bevel with collapsed UVs and a surviving horizontal run.
// Work before vertex reordering so the top and the sides can share corners.
bool repair_timber_uvs(std::vector<ZoneGpuVertex>& vertices, std::span<std::uint32_t> indices) {
    bool repaired = false;
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        const auto& a = vertices[indices[i]];
        const auto& b = vertices[indices[i + 1]];
        const auto& c = vertices[indices[i + 2]];
        const auto x = b.position - a.position, y = c.position - a.position;
        const auto face = glm::cross(x, y);
        const float area = glm::length(face);
        if (!(area > 1e-6f) || std::abs(face.z) > 0.85f * area) continue;
        const auto u = b.uv - a.uv, v = c.uv - a.uv;
        if (std::abs(u.x * v.y - u.y * v.x) > 0.0001f * area ||
            glm::length(u * y.z - v * x.z) < 0.02f * area) continue;
        // A bevel moves the seam off the authored plane. Only the flat
        // sides can be checked for a constant UV along the vertical.
        const auto horizontal = glm::cross(face, glm::vec3(0, 0, 1));
        if (std::abs(face.z) < 0.01f * area &&
            glm::length(u * glm::dot(y, horizontal) - v * glm::dot(x, horizontal)) > 0.001f * area * area)
            continue;

        // WLD terrain has a spare second UV set. Preserve the original on all
        // other triangles in this draw, including those sharing an edge.
        if (!repaired) {
            for (auto index : indices) vertices[index].uv2 = vertices[index].uv;
            repaired = true;
        }
        const int axis = std::abs(face.x) > std::abs(face.y) ? 1 : 0;
        for (auto& index : indices.subspan(i, 3)) {
            auto copy = vertices[index];
            copy.uv2 = glm::vec2(-copy.position.z, copy.position[axis] * 0.5f) * 0.25f;
            index = static_cast<std::uint32_t>(vertices.size());
            vertices.push_back(copy);
        }
    }
    return repaired;
}

// One object per 16-unit cell. Keep the widest base on a tie, so a sapling never
// displaces a large trunk. A radius below half a cell needs just four lookups.
assets::Image ground_contacts(const assets::Zone& zone) {
    assets::Image image;
    const auto span = zone.bounds_max - zone.bounds_min;
    if (!glm::all(glm::greaterThan(span, glm::vec3(0))) ||
        !glm::all(glm::lessThanEqual(span, glm::vec3(16384.f, 16384.f, 2048.f)))) return image;
    const auto width = static_cast<std::uint32_t>(std::ceil(span.x / 16.f));
    const auto height = static_cast<std::uint32_t>(std::ceil(span.y / 16.f));
    auto pack = [](float f) { return static_cast<std::byte>(std::lround(255.f * glm::clamp(f, 0.f, 1.f))); };
    std::unordered_map<const assets::Mesh*, float> radii;
    for (const auto& p : zone.placements) {
        const auto it = zone.objects.find(p.actor);
        if (it == zone.objects.end() || zone.object_animations.contains(p.actor) || zone.draw_objects.contains(p.actor))
            continue;
        const auto& mesh = it->second;
        auto [entry, fresh] = radii.try_emplace(&mesh, 0.f);
        if (fresh) {
            const bool rock = iglob("*rock*", p.actor) || iglob("*boulder*", p.actor);
            for (const auto& part : mesh.parts) {
                if (part.material >= mesh.materials.size() ||
                    std::size_t{part.first_index} + part.index_count > mesh.indices.size()) continue;
                const auto& m = mesh.materials[part.material];
                if (m.blend != assets::BlendMode::Opaque || m.frames.size() != 1 ||
                    (!rock && !iglob("*bark*", m.frames.front()))) continue;
                for (std::uint32_t j = 0; j < part.index_count; ++j) {
                    const auto i = mesh.indices[part.first_index + j];
                    if (i >= mesh.vertices.size()) continue;
                    const auto v = mesh.vertices[i].position;
                    if (rock || v.z <= 5.f) entry->second = std::max(entry->second, glm::length(glm::vec2(v)));
                }
            }
        }
        const float radius = entry->second * glm::length(glm::vec2(p.transform[0]));
        const auto local = glm::vec3(p.transform[3]) - zone.bounds_min;
        if (!(radius > 0.2f && radius < 7.f) || !glm::all(glm::greaterThanEqual(local, glm::vec3(0))) ||
            !glm::all(glm::lessThan(local, span))) continue;
        if (image.mips.empty()) {
            image.width = width;
            image.height = height;
            image.mips.emplace_back(width * height * 4u);
        }
        const auto grid = glm::vec2(local) / 16.f;
        const auto cell = glm::uvec2(grid);
        auto* pixel = image.mips[0].data() + 4 * (cell.y * width + cell.x);
        const auto reach = pack(std::min(7.9f, radius * 1.6f + 2.f) / 8.f);
        if (pixel[3] >= reach) continue;
        pixel[0] = pack(glm::fract(grid.x));
        pixel[1] = pack(glm::fract(grid.y));
        pixel[2] = pack(local.z / span.z);
        pixel[3] = reach;
    }
    return image;
}

// Original crossed leaf cards have normals pointing in opposite directions even along the
// same edge. Light them as a crown, with a smaller, drooping layer between the outer cards.
ClassicCanopy classic_canopy(const assets::Mesh& mesh) {
    if (mesh.front_ccw || mesh.sway_heights || mesh.heightmap_terrain || mesh.parts.size() != 2 ||
        mesh.vertices.size() > 128 || mesh.indices.size() > 384) return {};
    const assets::MeshPart* leaves = nullptr;
    bool bark = false;
    for (const auto& part : mesh.parts) {
        if (part.material >= mesh.materials.size() || part.lod_far > 0 || part.index_count == 0 ||
            part.index_count % 3 || std::size_t{part.first_index} + part.index_count > mesh.indices.size()) return {};
        const auto& mat = mesh.materials[part.material];
        if (mat.frames.size() != 1 || mat.eqg_shader != assets::EqgShader::None) return {};
        if (mat.blend == assets::BlendMode::Masked) leaves = &part;
        if (mat.blend == assets::BlendMode::Opaque && iglob("*bark*", mat.frames.front())) bark = true;
    }
    if (!bark || !leaves || leaves->index_count > 48) return {};

    glm::vec3 low(20000.f), high(-20000.f);
    std::array<bool, 128> leaf{};
    for (std::uint32_t j = 0; j < leaves->index_count; ++j) {
        const auto i = mesh.indices[leaves->first_index + j];
        if (i >= mesh.vertices.size()) return {};
        const auto p = mesh.vertices[i].position;
        if (!glm::all(glm::lessThan(glm::abs(p), glm::vec3(20000.f)))) return {};
        low = glm::min(low, p);
        high = glm::max(high, p);
        leaf[i] = true;
    }
    const glm::vec3 span = high - low;
    if (span.x < 2 || span.y < 2 || span.z < 2 || std::min(span.x, span.y) < 0.5f * std::max(span.x, span.y))
        return {};
    for (const auto& part : mesh.parts) {
        if (&part == leaves) continue;
        for (std::uint32_t j = 0; j < part.index_count; ++j) {
            const auto i = mesh.indices[part.first_index + j];
            if (i >= mesh.vertices.size() || leaf[i]) return {};
        }
    }

    ClassicCanopy result;
    result.mesh = mesh;
    auto& out = result.mesh;
    auto inner = *leaves;
    inner.first_index = static_cast<std::uint32_t>(out.indices.size());
    out.parts.push_back(inner);
    const glm::vec3 center = (low + high) * 0.5f;
    // Large overlapping crowns already fill much of the sky. Keep their extra alpha-tested
    // area near the core to limit overdraw in the scene and shadow passes.
    const float large = glm::smoothstep(55.f, 120.f, std::max(span.x, span.y));
    const float width = glm::mix(0.75f, 0.46f, large);
    const float height = glm::mix(0.78f, 0.54f, large);
    std::array<std::uint32_t, 128> copy{};
    for (std::uint32_t i = 0; i < mesh.vertices.size(); ++i) {
        if (!leaf[i]) continue;
        auto v = mesh.vertices[i];
        const auto offset = v.position - center;
        const glm::vec2 radial = 2.f * glm::vec2(offset) / glm::vec2(span);
        const float h = (v.position.z - low.z) / span.z;
        out.vertices[i].normal = glm::normalize(glm::vec3(radial, 0.25f + h));
        // Rotate 45 degrees around the crown, keeping its top and bottom inside the old bounds.
        const glm::vec2 turn = 0.70710678f * glm::vec2(radial.x - radial.y, radial.x + radial.y);
        const float drop = 0.09f * std::min(glm::length(radial), 1.f);
        v.position = center + span * glm::vec3(0.5f * width * turn, (h - 0.5f) * height - drop);
        v.normal = glm::normalize(glm::vec3(turn, 0.2f + 0.9f * h));
        copy[i] = static_cast<std::uint32_t>(out.vertices.size());
        result.sources.push_back(i);
        out.vertices.push_back(v);
    }
    for (std::uint32_t j = 0; j < leaves->index_count; ++j)
        out.indices.push_back(copy[mesh.indices[leaves->first_index + j]]);
    return result;
}

std::optional<FlagCloth> flag_cloth(const assets::Mesh& mesh) {
    const std::size_t count = mesh.vertices.size();
    if (mesh.cloth.size() != count || count == 0) return std::nullopt;
    for (const auto& part : mesh.parts)
        if (part.lod_far > 0.0f || std::size_t{part.first_index} + part.index_count > mesh.indices.size())
            return std::nullopt;

    // The cloth's level direction: the longer axis of its vertices seen from above.
    glm::vec2 middle(0.0f);
    std::size_t moving = 0;
    for (std::size_t i = 0; i < count; ++i)
        if (mesh.cloth[i]) middle += glm::vec2(mesh.vertices[i].position), ++moving;
    if (moving < 3 || moving == count) return std::nullopt;
    middle /= static_cast<float>(moving);
    float xx = 0.0f, yy = 0.0f, xy = 0.0f;
    for (std::size_t i = 0; i < count; ++i) {
        if (!mesh.cloth[i]) continue;
        const glm::vec2 d = glm::vec2(mesh.vertices[i].position) - middle;
        xx += d.x * d.x;
        yy += d.y * d.y;
        xy += d.x * d.y;
    }
    const float angle = 0.5f * std::atan2(2.0f * xy, xx - yy);
    glm::vec2 fly(std::cos(angle), std::sin(angle));

    // How far the cloth and the rest reach along it, and the cloth across it.
    struct Range {
        float low = std::numeric_limits<float>::max(), high = std::numeric_limits<float>::lowest();
        void add(float v) { low = std::min(low, v), high = std::max(high, v); }
        float span() const { return high - low; }
    };
    Range along, across, pole;
    for (std::size_t i = 0; i < count; ++i) {
        const glm::vec2 p(mesh.vertices[i].position);
        if (mesh.cloth[i]) {
            along.add(glm::dot(p, fly));
            across.add(fly.x * p.y - fly.y * p.x);
        } else {
            pole.add(glm::dot(p, fly));
        }
    }
    FlagCloth flag;
    // Hanging: a thin sheet, and along its top edge something still over most of its width, the bar. The game's bars are
    // longer than the cloth is wide; a pole beside or behind the cloth takes a small part of it.
    Range height, bar;
    for (std::size_t i = 0; i < count; ++i)
        if (mesh.cloth[i]) height.add(mesh.vertices[i].position.z);
    for (std::size_t i = 0; i < count; ++i) {
        const glm::vec3& p = mesh.vertices[i].position;
        if (!mesh.cloth[i] && std::abs(p.z - height.high) < 0.15f * height.span()) bar.add(glm::dot(glm::vec2(p), fly));
    }
    flag.hangs = height.span() > 0.5f && std::isfinite(height.span()) && across.span() < 0.35f * along.span() &&
                 std::min(bar.high, along.high) - std::max(bar.low, along.low) >= 0.6f * along.span();
    // Or flying: a thin sheet with a thin pole at one end. The game's poles take up to 0.17 of the cloth's length and
    // stand within 0.04 of its end.
    const float length = along.span(), stand = 0.5f * (pole.low + pole.high);
    if (!flag.hangs &&
        (!(length > 0.5f) || !std::isfinite(length) || !(across.span() < 0.35f * length) ||
         !(pole.span() < 0.35f * length) ||
         !(std::min(std::abs(stand - along.low), std::abs(stand - along.high)) < 0.2f * length)))
        return std::nullopt;
    flag.length = flag.hangs ? height.span() : length;
    flag.hoist = flag.hangs ? height.high : along.low;
    if (!flag.hangs && std::abs(stand - along.high) < std::abs(stand - along.low)) {
        fly = -fly;
        flag.hoist = -along.high;
    }
    flag.fly = glm::vec3(fly, 0.0f);

    flag.mesh = mesh;
    flag.mesh.indices.clear();
    const glm::vec3 face(-fly.y, fly.x, 0.0f);
    // A new vertex by its side and the mesh's vertices it lies between with their shares, in their order: triangles
    // that meet share the vertices of their common edge, so the cloth has no gaps.
    using Key = std::array<std::uint32_t, 7>;
    std::map<Key, std::uint32_t> made;
    const auto corner = [&](std::array<std::uint32_t, 3> v, std::array<std::uint32_t, 3> share, std::uint32_t cuts,
                            bool front) {
        std::array<std::pair<std::uint32_t, std::uint32_t>, 3> at;
        for (std::size_t k = 0; k < 3; ++k) at[k] = share[k] ? std::pair(v[k], share[k] * 840u / cuts) : std::pair(~0u, 0u);
        std::sort(at.begin(), at.end());
        const Key key{front, at[0].first, at[0].second, at[1].first, at[1].second, at[2].first, at[2].second};
        const auto [entry, fresh] = made.try_emplace(key, static_cast<std::uint32_t>(flag.mesh.vertices.size()));
        if (!fresh) return entry->second;
        FlagCloth::Corner c;
        assets::Vertex out = mesh.vertices[at[0].first];
        out.position = glm::vec3(0.0f);
        out.uv = out.uv2 = glm::vec2(0.0f);
        std::size_t nearest = 0;
        for (std::size_t k = 0; k < 3; ++k) {
            const bool used = at[k].second != 0;
            c.vertex[k] = used ? at[k].first : at[0].first;
            const float weight = static_cast<float>(at[k].second) / 840.0f;
            c.weight[static_cast<glm::length_t>(k)] = weight;
            const auto& from = mesh.vertices[c.vertex[k]];
            out.position += from.position * weight;
            out.uv += from.uv * weight;
            out.uv2 += from.uv2 * weight;
            if (at[k].second > at[nearest].second) nearest = k;
        }
        out.normal = front ? face : -face;
        flag.mesh.vertices.push_back(out);
        flag.added.push_back(c);
        flag.sources.push_back(c.vertex[nearest]);
        return entry->second;
    };
    // The same number of cuts for every triangle, so edges meet. The animated cloths are regular grids. A flag's, 6 to 8
    // cells long, needs about 24 for the ripple's shorter wave. A hanging one's are longer: 10 do. The ones the file holds
    // still are often one cell from bar to hem.
    std::uint32_t cuts = 4;
    if (flag.hangs) {
        float tallest = 0.0f;
        for (const auto& part : mesh.parts)
            for (std::uint32_t i = 0; i + 2 < part.index_count; i += 3) {
                Range cell;
                bool cloth = true;
                for (std::uint32_t k = 0; k < 3; ++k) {
                    const std::uint32_t v = mesh.indices[part.first_index + i + k];
                    cloth = cloth && v < count && mesh.cloth[v];
                    if (cloth) cell.add(mesh.vertices[v].position.z);
                }
                if (cloth) tallest = std::max(tallest, cell.span() / flag.length);
            }
        cuts = tallest <= 0.4f ? 2u : std::min(static_cast<std::uint32_t>(std::ceil(tallest * 8.0f)), 8u);
    }
    for (std::size_t p = 0; p < mesh.parts.size(); ++p) {
        const auto& part = mesh.parts[p];
        auto& cut = flag.mesh.parts[p];
        cut.first_index = static_cast<std::uint32_t>(flag.mesh.indices.size());
        for (std::uint32_t i = 0; i + 2 < part.index_count; i += 3) {
            const std::array<std::uint32_t, 3> v{mesh.indices[part.first_index + i], mesh.indices[part.first_index + i + 1],
                                                 mesh.indices[part.first_index + i + 2]};
            if (v[0] >= count || v[1] >= count || v[2] >= count) continue;
            if (!mesh.cloth[v[0]] || !mesh.cloth[v[1]] || !mesh.cloth[v[2]]) {
                flag.mesh.indices.insert(flag.mesh.indices.end(), v.begin(), v.end());
                continue;
            }
            const auto position = [&](std::size_t k) { return mesh.vertices[v[k]].position; };
            const glm::vec3 turned = glm::cross(position(1) - position(0), position(2) - position(0));
            const bool front = (glm::dot(turned, face) >= 0.0f) == mesh.front_ccw; // WLD: clockwise from the front
            const auto at = [&](std::uint32_t b, std::uint32_t c) {
                return corner(v, {cuts - b - c, b, c}, cuts, front);
            };
            for (std::uint32_t c = 0; c < cuts; ++c)
                for (std::uint32_t b = 0; b + c < cuts; ++b) {
                    const std::array<std::uint32_t, 3> lower{at(b, c), at(b + 1, c), at(b, c + 1)};
                    flag.mesh.indices.insert(flag.mesh.indices.end(), lower.begin(), lower.end());
                    if (b + c + 1 == cuts) continue;
                    const std::array<std::uint32_t, 3> upper{at(b + 1, c), at(b + 1, c + 1), at(b, c + 1)};
                    flag.mesh.indices.insert(flag.mesh.indices.end(), upper.begin(), upper.end());
                }
        }
        cut.index_count = static_cast<std::uint32_t>(flag.mesh.indices.size()) - cut.first_index;
    }
    if (flag.added.empty()) return std::nullopt;
    flag.mesh.cloth.clear(); // cut: its vertices are no longer the file's
    return flag;
}

BuiltInCloths built_in_cloths(const assets::Mesh& terrain) {
    BuiltInCloths out;
    const std::size_t count = terrain.vertices.size();
    if (terrain.cloth.size() != count || count == 0) return out;
    std::vector<std::uint8_t> holds(count, 0); // drawn, and no cloth
    std::map<std::uint32_t, std::vector<std::uint32_t>> cloth; // its triangles by material
    for (const auto& part : terrain.parts) {
        if (part.material >= terrain.materials.size() ||
            std::size_t{part.first_index} + part.index_count > terrain.indices.size())
            return {};
        if (terrain.materials[part.material].blend == assets::BlendMode::Invisible) continue;
        for (std::uint32_t i = part.first_index; i + 3 <= part.first_index + part.index_count; i += 3) {
            const std::array<std::uint32_t, 3> v{terrain.indices[i], terrain.indices[i + 1], terrain.indices[i + 2]};
            if (v[0] >= count || v[1] >= count || v[2] >= count) continue;
            if (terrain.cloth[v[0]] && terrain.cloth[v[1]] && terrain.cloth[v[2]]) {
                cloth[part.material].push_back(i);
            } else {
                for (const std::uint32_t k : v) holds[k] = !terrain.cloth[k];
            }
        }
    }
    struct Piece {
        assets::Mesh mesh;
        std::vector<std::uint32_t> triangles;
        glm::vec3 low{std::numeric_limits<float>::max()}, high{std::numeric_limits<float>::lowest()};
    };
    std::vector<Piece> pieces;
    for (const auto& [material, list] : cloth)
        for (auto& triangles : assets::joined_pieces(terrain, list)) {
            Piece piece;
            piece.mesh.front_ccw = terrain.front_ccw;
            piece.mesh.materials.push_back(terrain.materials[material]);
            std::unordered_map<std::uint32_t, std::uint32_t> copy;
            for (const std::uint32_t t : triangles)
                for (std::uint32_t k = 0; k < 3; ++k) {
                    const std::uint32_t v = terrain.indices[t + k];
                    const auto [entry, fresh] =
                        copy.try_emplace(v, static_cast<std::uint32_t>(piece.mesh.vertices.size()));
                    if (fresh) {
                        piece.mesh.vertices.push_back(terrain.vertices[v]);
                        piece.low = glm::min(piece.low, terrain.vertices[v].position);
                        piece.high = glm::max(piece.high, terrain.vertices[v].position);
                    }
                    piece.mesh.indices.push_back(entry->second);
                }
            assets::MeshPart part;
            part.index_count = static_cast<std::uint32_t>(piece.mesh.indices.size());
            piece.mesh.parts.push_back(part);
            piece.mesh.cloth.assign(piece.mesh.vertices.size(), 1);
            piece.triangles = std::move(triangles);
            // Where flag_cloth looks for the bar, and a little past the cloth's sides.
            const glm::vec3 size = piece.high - piece.low;
            const float past = 0.35f * glm::length(glm::vec2(size));
            piece.low = {piece.low.x - past, piece.low.y - past, piece.high.z - 0.15f * size.z};
            piece.high = {piece.high.x + past, piece.high.y + past, piece.high.z + 0.15f * size.z};
            pieces.push_back(std::move(piece));
        }
    // The terrain's vertices there. The pieces are in squares, as a city has many of both.
    constexpr float kSquare = 128.0f;
    const auto square = [](float v) { return static_cast<std::int64_t>(std::floor(v / kSquare)); };
    const auto key = [](std::int64_t x, std::int64_t y) { return (x << 32) ^ (y & 0xffffffffLL); };
    std::unordered_map<std::int64_t, std::vector<std::uint32_t>> squares;
    for (std::uint32_t n = 0; n < pieces.size(); ++n) {
        const Piece& piece = pieces[n];
        if (!(std::abs(piece.low.x) + std::abs(piece.low.y) + std::abs(piece.high.x) + std::abs(piece.high.y) < 4e5f) ||
            piece.high.x - piece.low.x > 4096.0f || piece.high.y - piece.low.y > 4096.0f)
            continue; // no banner
        for (auto y = square(piece.low.y); y <= square(piece.high.y); ++y)
            for (auto x = square(piece.low.x); x <= square(piece.high.x); ++x) squares[key(x, y)].push_back(n);
    }
    for (std::size_t v = 0; v < count; ++v) {
        if (!holds[v]) continue;
        const glm::vec3& p = terrain.vertices[v].position;
        if (!(std::abs(p.x) + std::abs(p.y) < 4e5f)) continue;
        const auto near = squares.find(key(square(p.x), square(p.y)));
        if (near == squares.end()) continue;
        for (const std::uint32_t n : near->second)
            if (glm::all(glm::greaterThanEqual(p, pieces[n].low)) && glm::all(glm::lessThanEqual(p, pieces[n].high))) {
                pieces[n].mesh.vertices.push_back(terrain.vertices[v]);
                pieces[n].mesh.cloth.push_back(0);
            }
    }
    out.triangles.assign(terrain.indices.size() / 3, 0);
    for (const Piece& piece : pieces) {
        auto flag = flag_cloth(piece.mesh);
        if (!flag || !flag->hangs) continue; // it is drawn with the terrain, still
        for (const std::uint32_t t : piece.triangles) out.triangles[t / 3] = 1;
        out.cloths.push_back(std::move(*flag));
    }
    return out;
}

void wave_flag(const FlagCloth& flag, const glm::mat4& transform, std::span<ZoneGpuVertex> vertices,
               const ClothRoom& room) {
    if (vertices.size() != flag.mesh.vertices.size() || flag.added.size() > vertices.size()) return;
    const std::size_t original = vertices.size() - flag.added.size();
    for (std::size_t i = 0; i < flag.added.size(); ++i) {
        const auto& c = flag.added[i];
        std::uint32_t color = 0;
        for (int channel = 0; channel < 32; channel += 8) {
            float sum = 0.5f;
            for (std::size_t k = 0; k < 3; ++k)
                sum += static_cast<float>((vertices[c.vertex[k]].color >> channel) & 0xffu) *
                       c.weight[static_cast<glm::length_t>(k)];
            color |= std::min(static_cast<std::uint32_t>(sum), 255u) << channel;
        }
        vertices[original + i].color = color;
    }
    const glm::vec3 fly = glm::mat3(transform) * flag.fly;
    const float scale = glm::length(fly), level = glm::length(glm::vec2(fly));
    const glm::vec3 up = glm::mat3(transform) * glm::vec3(0.0f, 0.0f, 1.0f);
    if (flag.hangs && !(up.z >= 0.9f * glm::length(up))) return;
    // The ripple goes across the cloth and level: one placed on its side stands still.
    if (!(scale > 0.0f) || !std::isfinite(scale) || level < 0.9f * scale) return;
    const float phase = glm::fract(glm::dot(glm::vec2(transform[3]), glm::vec2(0.0131f, 0.0173f)));
    glm::vec2 across = glm::vec2(-fly.y, fly.x) / level;
    if (flag.hangs) {
        // The phase keeps clear of the whole numbers `open` is in.
        const float open = std::clamp(std::round(room.open * 8.0f) - 1.0f, 0.0f, 7.0f);
        const auto side = [](float r) { return std::floor(std::clamp(r / kClothSwing, 0.0f, 1.0f) * 15.0f + 1e-3f); };
        const float sides = side(room.front) + 16.0f * side(room.back);
        across *= 1.05f + 0.9f * phase + open;
        for (std::size_t i = original; i < vertices.size(); ++i)
            vertices[i].light_or_sway =
                glm::vec4(across, -2.0f - std::clamp(flag.share(flag.mesh.vertices[i].position), 0.0f, 1.0f) - 2.0f * sides,
                          flag.length * glm::length(up));
        return;
    }
    across *= 1.0f + phase;
    for (std::size_t i = original; i < vertices.size(); ++i) {
        const float along = std::clamp(flag.share(flag.mesh.vertices[i].position), 1e-4f, 1.0f);
        vertices[i].light_or_sway = glm::vec4(across, -along, flag.length * scale);
    }
}

bool floating_willow(std::string_view zone, std::string_view actor, glm::vec3 origin) {
    if (actor != "TREE72_ACTORDEF" || !iequals(zone, "qey2hh1")) return false;
    // The two by the road and a third elsewhere in the zone share the same placement height.
    const glm::vec2 xy(origin);
    return std::abs(origin.z + 3.936f) < 0.01f &&
           (xy == glm::vec2(26, -2369) || xy == glm::vec2(54, -2460) || xy == glm::vec2(-1735, -5223));
}

void extend_willow_base(std::span<ZoneGpuVertex> vertices, float origin_z) {
    // Only the bottom ring lies below the pivot on TREE72 (also the bottom of the generated far cards).
    // The lowest ground is about 9.3 units below that pivot. Leave the lean, crown and sway weights intact.
    for (auto& v : vertices)
        if (v.position.z < origin_z) v.position.z = std::min(v.position.z, origin_z - 11.0f);
}

void ZoneGpuVertex::set_normal(glm::vec3 n) {
    if (!(glm::dot(n, n) > 0.0f)) {
        normal = {0, 0};
        return;
    }
    const glm::vec2 p = assets::octahedral_uv(n) * 2.0f - 1.0f;
    normal = {static_cast<std::int16_t>(meshopt_quantizeSnorm(p.x, 16)),
              static_cast<std::int16_t>(meshopt_quantizeSnorm(p.y, 16))};
}

glm::vec3 ZoneGpuVertex::unpack_normal() const {
    return assets::octahedral_direction(glm::vec2(normal) * (0.5f / 32767.0f) + 0.5f);
}

std::vector<std::uint32_t> first_equal_vertex(std::span<const ZoneGpuVertex> vertices) {
    std::vector<std::uint32_t> result(vertices.size());
    if (vertices.empty()) return result;
    // One thread took 1.3 s over Jaggedpine's 17 million, so the zone is split by hash: equal vertices hash alike, so
    // each share finds its own, and the answer does not depend on the threads.
    core::WorkerPool pool(std::clamp(std::thread::hardware_concurrency() / 2, 1u, kWeldShares) - 1);
    std::vector<std::uint32_t> hashes(vertices.size());
    pool.parallel_for(vertices.size(), kWeldGrain, [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) hashes[i] = vertex_hash(vertices[i]);
    });
    pool.parallel_for(kWeldShares, 1, [&](std::size_t begin, std::size_t end) {
        for (auto share = static_cast<std::uint32_t>(begin); share < end; ++share)
            weld_share(vertices, hashes, share, result);
    });
    return result;
}

ZoneVertexOrder::ZoneVertexOrder(std::size_t vertex_count) : remap_(vertex_count, kUnused) {}

void ZoneVertexOrder::optimize_opaque(std::span<std::uint32_t> indices) {
    // Skip small chunks to avoid a separate optimizer allocation for every small prop.
    if (indices.size() < 32 * 3) return;
    local_.clear();
    original_.clear();
    for (const auto index : indices) {
        auto& slot = remap_[index];
        if (slot == kUnused) {
            slot = static_cast<unsigned int>(original_.size());
            original_.push_back(index);
        }
        local_.push_back(slot);
    }
    if (original_.size() < indices.size()) {
        meshopt_optimizeVertexCache(indices.data(), local_.data(), indices.size(), original_.size());
        for (auto& index : indices) index = original_[index];
    }
    for (const auto index : original_) remap_[index] = kUnused;
}

void optimize_opaque_ranges(std::span<std::uint32_t> indices, std::span<const IndexRange> ranges,
                            std::size_t vertex_count) {
    if (ranges.empty()) return;
    // meshoptimizer's pass over 23 million triangles is seconds of one thread; a range shares nothing with another.
    const unsigned threads = std::clamp(std::thread::hardware_concurrency() / 2, 1u, kOrderThreads);
    core::WorkerPool pool(threads - 1);
    std::atomic<std::size_t> next{0};
    pool.parallel_for(threads, 1, [&](std::size_t begin, std::size_t end) {
        for (std::size_t share = begin; share < end; ++share) {
            ZoneVertexOrder order(vertex_count);
            // One at a time: ranges differ a hundredfold in size.
            for (std::size_t i = next++; i < ranges.size(); i = next++)
                order.optimize_opaque(indices.subspan(ranges[i].first, ranges[i].count));
        }
    });
}

void ZoneVertexOrder::optimize_fetch(std::vector<ZoneGpuVertex>& vertices, std::span<std::uint32_t> indices) {
    assert(vertices.size() == remap_.size());
    if (indices.empty()) {
        vertices.clear();
        return;
    }
    const auto count = meshopt_optimizeVertexFetchRemap(remap_.data(), indices.data(), indices.size(), vertices.size());
    for (auto& index : indices) index = remap_[index];
    // Move the destination along with its vertex. Each swap settles one vertex, leaving unused ones
    // in the tail without allocating a second zone-sized vertex array.
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        while (remap_[i] != kUnused && remap_[i] != i) {
            const auto to = remap_[i];
            std::swap(vertices[i], vertices[to]);
            std::swap(remap_[i], remap_[to]);
        }
    }
    vertices.resize(count);
}

} // namespace hailstone::render
