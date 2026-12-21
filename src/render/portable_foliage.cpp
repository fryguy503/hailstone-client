#include "render/portable_foliage.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>

#include <glm/gtc/type_ptr.hpp>

#include "assets/texture_overrides.h"
#include "assets/zone.h"
#include "assets/zone_flora.h"
#include "render/flora_growth.h"
#include "render/flora_rules.h"
#include "render/renderer.h"

namespace hailstone::render {

namespace {

// Bound the expanded meshes, including the replay copy that Renderer keeps. Allow
// one tile to cross the limit plus the three under construction. Limit uploads
// after a turn into cached tiles too.
constexpr std::size_t kTileVertices = 262144, kCacheVertices = 2000000;
constexpr std::size_t kMaxTiles = 512;
constexpr std::size_t kTextures = 64;
constexpr std::size_t kLawn = kTextures; // untextured blades use the white texture

struct Batch {
    std::size_t slot;
    std::uint32_t first, count;
};

struct Mesh {
    glm::vec3 eye;
    Box bounds;
    std::uint32_t plants = 0;
    bool meadow = false;
    std::size_t size = 0;
    std::vector<rhi::Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<Batch> batches;
    Renderer* owner = nullptr;
    rhi::Buffer vb, ib;

    ~Mesh() {
        // Jobs discarded before the render thread takes them own no GPU objects.
        if (owner) {
            owner->release(vb);
            owner->release(ib);
        }
    }

    void upload(Renderer& renderer) {
        owner = &renderer;
        if (!vb.id) vb = renderer.vertices(vertices);
        ib = renderer.indices(indices);
        std::vector<rhi::Vertex>().swap(vertices);
        std::vector<std::uint32_t>().swap(indices);
    }

    void vertex(glm::vec3 p, glm::vec2 uv, glm::vec3 tint, glm::vec4 motion, glm::vec3 reach,
                float alpha = 255.0f) {
        if (vertices.empty()) bounds = {p - reach, p + reach};
        else {
            bounds.min = glm::min(bounds.min, p - reach);
            bounds.max = glm::max(bounds.max, p + reach);
        }
        auto byte = [](float c) { return static_cast<std::uint8_t>(std::clamp(c, 0.0f, 255.0f) + 0.5f); };
        vertices.push_back({p.x, p.y, p.z, uv.x, uv.y, byte(tint.r), byte(tint.g), byte(tint.b),
                            byte(alpha), motion.x, motion.y, motion.z, motion.w});
    }
};

struct Grown {
    std::shared_ptr<Mesh> mesh;
    bool stale = false;
};

struct UploadBudget {
    std::size_t tiles = 0, vertices = 0;

    // Roughly 3 MB of new vertices and indices per frame. Let a single
    // larger tile through on its own so dense lawns always make progress.
    bool take(std::size_t count) {
        if (tiles >= 3 || (tiles && vertices + count > 65536)) return false;
        ++tiles;
        vertices += count;
        return true;
    }
};

glm::vec3 color(std::uint32_t rgba) {
    return glm::vec3(rgba & 255u, (rgba >> 8) & 255u, (rgba >> 16) & 255u);
}

void plant(Mesh& mesh, std::vector<std::uint32_t>& indices, const assets::FloraInstance& p,
           const assets::eqg::FloraDefinition& def, float fade) {
    const glm::vec3 tint = def.inherit_vertex_color ? color(p.color) : glm::vec3(128);
    const int quarter = std::clamp(def.texture_index, 0, 3);
    const glm::vec2 uv = def.quad_texture ? glm::vec2(quarter & 1, quarter >> 1) * 0.5f : glm::vec2(0);
    const float side = def.quad_texture ? 0.5f : 1.0f;
    const float angle = glm::radians(p.rotation);
    glm::vec3 across = glm::vec3(std::cos(angle), std::sin(angle), 0) * (p.width * fade * 0.5f);
    const glm::vec3 top = p.position + glm::vec3(0, 0, p.height * fade);
    const glm::vec4 root(0, 0, 0, -1);
    glm::vec4 tip(0);
    if (def.sway && std::isfinite(def.sway_displacement) && std::isfinite(def.sway_period)) {
        const auto axis = glm::vec2(std::cos(angle + 0.7f), std::sin(angle + 0.7f));
        tip = glm::vec4(axis * (def.sway_displacement * p.height * fade),
                        glm::dot(glm::vec2(p.position), glm::vec2(0.13f, 0.071f)),
                        6.2831853f / std::max(def.sway_period, 0.1f));
    }
    const glm::vec3 reach(glm::abs(glm::vec2(tip)), 0);
    for (int i = 0; i < (def.cross ? 2 : 1); ++i) {
        const auto v = static_cast<std::uint32_t>(mesh.vertices.size());
        mesh.vertex(p.position - across, uv + glm::vec2(0, side), tint, root, glm::vec3(0));
        mesh.vertex(p.position + across, uv + glm::vec2(side), tint, root, glm::vec3(0));
        mesh.vertex(top + across, uv + glm::vec2(side, 0), tint, tip, reach);
        mesh.vertex(top - across, uv, tint, tip, reach);
        indices.insert(indices.end(), {v, v + 1, v + 2, v, v + 2, v + 3});
        across = glm::vec3(-across.y, across.x, 0);
    }
}

// lawn.vert's independent seed per patch and blade. A change in density keeps the
// surviving blades rooted at the same points on the terrain's plane.
std::uint32_t mix_bits(std::uint32_t x) {
    x = (x ^ (x >> 16)) * 0x7feb352du;
    x = (x ^ (x >> 15)) * 0x846ca68bu;
    return x ^ (x >> 16);
}

glm::vec2 fractions(std::uint32_t bits) {
    return glm::vec2(bits & 0xffffu, bits >> 16) / 65535.0f;
}

// Unlike the native instanced draw, each strip consumes cached vertices. Keep
// three per blade throughout the tile before spending eight more on each nearby
// tuft. On dense tiles, fade out these extra shoots sooner rather than leaving
// the last rows of the tile bare when the upload limit is reached.
struct LawnBudget {
    float tuft_end = kLawnMid;
    float share = 1.0f;
};

LawnBudget lawn_budget(std::span<const assets::FloraInstance> plants, const glm::vec3& eye,
                       float reach, float density) {
    std::size_t base = 0, other = 0;
    constexpr float step = 10.0f;
    std::array<std::size_t, static_cast<std::size_t>(kLawnMid / step)> extra{};
    for (const auto& p : plants) {
        if (p.definition != assets::kLawnDefinition) {
            other += 8;
            continue;
        }
        const float distance = glm::distance(p.position, eye);
        if (!(distance < reach) || !(p.cover > 0)) continue;
        const auto blades = static_cast<std::size_t>(std::ceil(lawn_blades(distance, density)));
        base += blades * 3;
        if (distance < kLawnMid) extra[static_cast<std::size_t>(distance / step)] += blades * 8;
    }
    if (!base) return {};
    const auto limit = kTileVertices - std::min(kTileVertices, other);
    if (base > limit) return {0, static_cast<float>(limit) / static_cast<float>(base)};
    for (std::size_t i = 0; i < extra.size(); ++i) {
        base += extra[i];
        if (base > limit) return {static_cast<float>(i) * step};
    }
    return {};
}

struct Blade {
    float height, turn, facing, lean, width, shade;
};

void shoot(Mesh& mesh, std::vector<std::uint32_t>& indices, const glm::vec3& root, glm::vec3 ground,
           Blade b, float phase, float far_shape, bool shoulder) {
    const auto v = static_cast<std::uint32_t>(mesh.vertices.size());
    const auto lean = glm::vec2(std::cos(b.turn), std::sin(b.turn)) * b.lean;
    const glm::vec4 motion(lean, b.height, phase);
    auto level = [&](float t) {
        const float facing = b.facing + (phase - 3.14159265f) * 0.22f * t * (1.0f - far_shape);
        const float profile = (1.0f - t) * glm::mix(0.55f + 1.35f * t, 1.12f, far_shape);
        const auto across = glm::vec3(std::cos(facing), std::sin(facing), 0) * (b.width * 0.5f * profile);
        const auto p = root + glm::vec3(0, 0, t * b.height);
        // rhi_foliage.glsl recovers t from the integer part of v, and the
        // curve flattening from its fraction. The unused alpha holds shade.
        const glm::vec2 uv(facing, 2.0f * t + 0.5f * far_shape);
        const float limit = t * b.height * 0.9f;
        const glm::vec3 reach(limit, limit, 0);
        mesh.vertex(p - across, uv, ground, motion, reach, b.shade * 170.0f);
        if (t < 1.0f) mesh.vertex(p + across, uv, ground, motion, reach, b.shade * 170.0f);
    };
    level(0.0f);
    if (shoulder) level(0.5f);
    level(1.0f);
    if (shoulder) indices.insert(indices.end(), {v, v + 1, v + 3, v, v + 3, v + 2, v + 2, v + 3, v + 4});
    else indices.insert(indices.end(), {v, v + 1, v + 2});
}

void lawn(Mesh& mesh, std::vector<std::uint32_t>& indices, const assets::FloraInstance& p,
          float distance, float density, float fade, LawnBudget budget) {
    if (!(p.cover > 0) || !std::isfinite(p.slope.x) || !std::isfinite(p.slope.y)) return;
    // The shader's patch seed uses a signed 32-bit quarter-unit grid.
    if (std::abs(p.position.x) >= 536870912.0f || std::abs(p.position.y) >= 536870912.0f) return;
    const auto stride = lawn_patch_stride(glm::vec2(p.position));
    fade *= lawn_patch_fade(stride, distance);
    if (fade <= 0) return;
    const float side = lawn_patch_side(stride, distance) * (p.width / assets::kLawnCell);
    const float width = lawn_blade_width(distance, density) * (side / assets::kLawnCell);
    const float blades = lawn_blades(distance, density);
    const glm::vec3 ground = color(p.color);
    const glm::ivec2 cell(glm::floor(glm::vec2(p.position) * 4.0f));
    const auto seed = mix_bits(static_cast<std::uint32_t>(cell.x) * 73856093u ^
                               static_cast<std::uint32_t>(cell.y) * 19349663u);
    const auto shift = fractions(seed);
    const float cover = std::round(std::min(p.cover, 1.0f) * 255.0f) / 255.0f;
    const bool tuft = distance < budget.tuft_end;
    const float far_shape = tuft ? glm::smoothstep(std::min(kLawnNear, budget.tuft_end * 0.5f),
                                                   budget.tuft_end, distance) : 1.0f;
    const float shown = budget.share < 1.0f ? std::floor(std::ceil(blades) * budget.share) : blades;
    for (std::uint32_t i = 0; static_cast<float>(i) < shown; ++i) {
        if (mesh.vertices.size() + (tuft ? 11 : 3) > kTileVertices) break;
        const auto initial = mix_bits(seed ^ i * 83492791u);
        if (fractions(mix_bits(initial ^ 0x5bd1e995u)).x >= cover) continue;
        auto state = initial;
        auto next = [&] {
            state = mix_bits(state + 0x9e3779b9u);
            return fractions(state).x;
        };
        const float blade = static_cast<float>(i);
        auto offset = (glm::fract(shift + blade * glm::vec2(0.7548776662f, 0.5698402910f)) - 0.5f) * side;
        offset += (fractions(mix_bits(initial ^ 0xac9be31du)) - 0.5f) *
                  glm::min(glm::vec2(0.18f * side), side - 2.0f * glm::abs(offset));
        auto foot = [&](glm::vec2 at) { return p.position + glm::vec3(at, glm::dot(at, p.slope)); };
        const auto root = foot(offset);
        const auto g = glm::vec2(root) * 0.011f;
        const float comb = std::sin(g.x + std::sin(g.y * 1.7f) * 1.3f) * 1.6f +
                           std::sin(g.y * 0.8f - g.x * 0.6f + 2.0f) * 1.2f;
        // Keep the draw order of lawn.vert's random numbers. Adjacent shoots
        // share the centre's comb and meadow variation at their common root.
        Blade b{};
        b.height = p.height * fade * (0.85f + 0.25f * next()) * glm::smoothstep(0.0f, 1.0f, shown - blade);
        b.turn = comb + (next() - 0.5f) * 0.9f;
        b.facing = next() * 6.2831853f;
        b.lean = b.height * (0.4f + 0.25f * next());
        b.width = width * (0.8f + 0.4f * next());
        b.shade = 0.94f + 0.12f * next();
        if (mesh.meadow) {
            const auto xy = glm::vec2(root);
            const float clump = std::sin(glm::dot(xy, glm::vec2(0.71f, -0.38f)) + std::sin(xy.y)) *
                                std::sin(glm::dot(xy, glm::vec2(0.24f, 0.59f)));
            const float size = next();
            const float fringe = glm::mix(0.51f + 0.43f * size + 0.22f * clump, 1.0f, cover);
            b.height *= std::clamp(0.65f + 0.44f * size + 0.19f * clump, 0.45f, 1.0f) * std::min(fringe, 1.0f);
            b.lean *= 0.35f + 0.66f * next();
            b.turn += 1.15f * clump + 3.5f * (next() - 0.5f);
            b.width *= 0.66f + 0.34f * next();
            b.shade *= 0.86f + 0.25f * size + 0.10f * clump;
        } else {
            b.turn += (next() - 0.5f) * 1.8f;
            b.lean *= 0.55f + 0.65f * next();
            const float stature = 0.72f + 0.28f * next();
            b.height *= stature;
            b.lean *= stature;
            b.shade *= 0.8f + 0.24f * stature;
        }
        const float phase = next() * 6.2831853f;
        const auto branch_seed = state;
        auto centre = b;
        centre.width *= glm::mix(0.78f, 1.0f, far_shape);
        shoot(mesh, indices, root, ground, centre, phase, far_shape, tuft);
        if (!tuft) continue;
        for (float sign : {-1.0f, 1.0f}) {
            const auto spread = fractions(mix_bits(initial ^ (sign < 0 ? 0xafa1u : 0x2facu))) - 0.5f;
            const auto at = offset + spread * glm::min(glm::vec2(0.24f), side - 2.0f * glm::abs(offset));
            state = mix_bits(branch_seed ^ (sign < 0 ? 0x3137u : 0x91c5u));
            auto branch = b;
            branch.height *= (0.48f + 0.43f * next()) * (1.0f - far_shape);
            branch.lean = branch.height * (0.28f + 0.39f * next());
            branch.turn += sign * (0.85f + 1.3f * next());
            branch.facing += sign * (0.65f + 1.5f * next());
            branch.width *= (0.72f + 0.35f * next()) * (1.0f - far_shape);
            branch.shade *= 0.83f + 0.21f * next();
            shoot(mesh, indices, foot(at), ground, branch, phase, far_shape, false);
        }
    }
}

struct View {
    glm::vec3 camera;
    float reach, density;
    bool distant, meadow;
};

Grown grow(const assets::ZoneFlora& flora, std::span<const std::size_t> slots,
           std::uint32_t t, const assets::FloraCover& cover, const View& view) {
    auto mesh = std::make_shared<Mesh>();
    mesh->eye = view.camera;
    mesh->meadow = view.meadow;
    const auto& tile = flora.tiles[t];
    std::vector<assets::FloraInstance> grown;
    std::span<const assets::FloraInstance> plants;
    if (flora.grower) {
        flora.grower->grow(t, grown, nullptr, cover, view.distant);
        plants = grown;
    } else if (tile.count <= assets::kMaxFloraPerTile &&
               std::uint64_t(tile.first) + tile.count <= flora.instances.size()) {
        plants = std::span<const assets::FloraInstance>(flora.instances).subspan(tile.first, tile.count);
    }

    const auto budget = lawn_budget(plants, view.camera, view.reach, view.density);
    std::array<std::vector<std::uint32_t>, kTextures + 1> by_texture;
    for (std::uint32_t j = 0; j < plants.size() && mesh->vertices.size() + 8 <= kTileVertices; ++j) {
        const auto& p = plants[j];
        const float distance = glm::distance(view.camera, p.position);
        if (!(distance < view.reach) || !(p.width > 0 && p.height > 0) ||
            !std::isfinite(p.width) || !std::isfinite(p.height) || !std::isfinite(p.rotation)) continue;
        float fade = std::min(1.0f, (view.reach - distance) / (view.reach * 0.2f));
        const auto start = mesh->vertices.size();
        if (p.definition == assets::kLawnDefinition) {
            lawn(*mesh, by_texture[kLawn], p, distance, view.density, fade, budget);
        } else {
            if (p.definition >= slots.size() || slots[p.definition] >= kTextures) continue;
            if (distance > kFloraReach) {
                const auto key = flora.grower ? t * 65537u + j : tile.first + j;
                const float rank = static_cast<float>(((key * 2654435761u) >> 8) & 0xffffu) / 65536.0f;
                fade *= flora_coverage(flora_keep(distance), rank);
                if (fade <= 0) continue;
            }
            plant(*mesh, by_texture[slots[p.definition]], p, flora.definitions[p.definition], fade);
        }
        if (mesh->vertices.size() > start) ++mesh->plants;
    }
    mesh->size = mesh->vertices.size();
    mesh->indices.reserve(mesh->size);
    for (std::size_t i = 0; i < by_texture.size(); ++i) {
        const auto& batch = by_texture[i];
        if (batch.empty()) continue;
        mesh->batches.push_back({i, static_cast<std::uint32_t>(mesh->indices.size()), static_cast<std::uint32_t>(batch.size())});
        mesh->indices.insert(mesh->indices.end(), batch.begin(), batch.end());
    }
    return {std::move(mesh)};
}

} // namespace

struct PortableFoliage::Data {
    Data(Renderer& owner, const assets::ZoneFlora& source)
        : renderer(owner), flora(source), active(source.tiles.size()) {}
    ~Data() {
        for (auto texture : textures) renderer.release(texture);
    }

    Renderer& renderer;
    const assets::ZoneFlora& flora;
    std::vector<rhi::Texture> textures;
    std::vector<std::size_t> slots;
    CoverSource cover;
    View view{glm::vec3(0), kFloraReach, 1.0f, false, false};
    std::vector<std::pair<float, std::uint32_t>> nearby;
    std::vector<Box> draw_bounds;
    std::vector<bool> active;
    // The previously uploaded tile still draws if its replacement is waiting
    // for upload space. Uploaded meshes no longer own CPU vertex/index arrays.
    std::unordered_map<std::uint32_t, std::shared_ptr<Mesh>> resident;
    FloraGrowth<Grown> growth; // Joins the worker before flora and slots can go away.

    bool usable(const glm::vec3& camera) const {
        return !flora.empty() && flora.tile_size > 0 && std::isfinite(flora.tile_size) &&
               std::isfinite(camera.x) && std::isfinite(camera.y) && std::isfinite(camera.z);
    }

    Mesh* prepare(std::uint32_t t, const Frustum& frustum, UploadBudget* budget) {
        const auto it = growth.grown().find(t);
        if (it == growth.grown().end()) return nullptr;
        const auto& mesh = it->second.mesh;
        if (!mesh->size || !box_in_frustum(frustum, mesh->bounds)) {
            if (!mesh->ib.id) resident.erase(t);
            return nullptr;
        }
        if (!mesh->ib.id) {
            if (budget && !budget->take(mesh->size)) {
                const auto last = resident.find(t);
                return last == resident.end() ? nullptr : last->second.get();
            }
            mesh->upload(renderer);
            resident.insert_or_assign(t, mesh);
        }
        return mesh.get();
    }

    void update(bool exact = false) {
        for (const auto& entry : nearby) active[entry.second] = false;
        nearby.clear();
        const glm::vec2 eye(view.camera);
        for (std::uint32_t t = 0; t < flora.tiles.size(); ++t) {
            const auto lo = flora.tiles[t].min;
            const auto delta = glm::clamp(eye, lo, lo + glm::vec2(flora.tile_size)) - eye;
            const auto d2 = glm::dot(delta, delta);
            if (d2 <= view.reach * view.reach) nearby.emplace_back(d2, t);
        }
        if (nearby.size() > kMaxTiles) {
            std::partial_sort(nearby.begin(), nearby.begin() + kMaxTiles, nearby.end());
            nearby.resize(kMaxTiles);
        } else {
            std::sort(nearby.begin(), nearby.end());
        }
        std::size_t total = 0, keep = 0;
        for (const auto& entry : nearby) {
            // Keep the tile that crossed the budget. Dropping it here would
            // schedule it again on the next frame with no record of its size.
            if (total >= kCacheVertices) break;
            auto it = growth.grown().find(entry.second);
            if (it != growth.grown().end()) total += it->second.mesh->size;
            active[entry.second] = true;
            ++keep;
        }
        nearby.resize(keep);
        std::erase_if(resident, [&](const auto& entry) { return !active[entry.first]; });
        // Refresh the baked distance fade and blade count in steps, less often
        // in distant tiles. Keep drawing the previous mesh until its replacement arrives.
        growth.regrow([&](std::uint32_t t) {
            const auto it = growth.grown().find(t);
            if (it == growth.grown().end() || it->second.stale) return false;
            if (exact) return it->second.mesh->eye != view.camera;
            const auto delta = it->second.mesh->eye - view.camera;
            const auto to_tile = flora.tiles[t].min + glm::vec2(0.5f * flora.tile_size) - eye;
            return glm::dot(delta, delta) > std::max(24.0f * 24.0f, glm::dot(to_tile, to_tile) * 0.0256f);
        });
        growth.update(nearby, [&](std::uint32_t t) { return active[t]; }, [&](std::uint32_t t) {
            CoverTest extra;
            if (cover && flora.grower) {
                const auto lo = flora.tiles[t].min;
                extra = cover(lo - assets::kFloraCoverMargin, lo + flora.tile_size + assets::kFloraCoverMargin);
            }
            return [&source = flora, names = std::span<const std::size_t>(slots), t,
                    extra = std::move(extra), snapshot = view] { return grow(source, names, t, extra, snapshot); };
        });
    }
};

PortableFoliage::PortableFoliage(Renderer& renderer, const assets::Zone& zone)
    : data_(std::make_unique<Data>(renderer, zone.flora)) {
    auto& d = *data_;
    if (d.flora.empty()) return;
    d.textures.reserve(kTextures);
    const std::uint32_t white = 0xffffffffu;
    d.textures.push_back(renderer.texture(1, 1, std::as_bytes(std::span(&white, 1))));
    std::map<std::string, std::size_t> loaded;
    for (const auto& def : d.flora.definitions) {
        // As in FloraRenderer, suppress a missing donor picture, but keep a
        // native radial plant with the neutral texture when its picture is absent.
        auto [it, inserted] = loaded.try_emplace(def.texture, d.flora.grower ? kTextures : 0);
        if (inserted && !def.texture.empty() && d.textures.size() < kTextures) {
            std::optional<std::vector<std::byte>> bytes;
            if (d.flora.grower) {
                for (const auto& donor : d.flora.donors)
                    if (donor && (bytes = donor->read(def.texture))) break;
            } else bytes = zone.read_file(def.texture);
            auto image = assets::decode_game_texture(def.texture, bytes, {.reads_alpha = true});
            if (image && !image->mips.empty()) {
                if (image->format != assets::PixelFormat::RGBA8) *image = assets::to_rgba8(*image);
                it->second = d.textures.size();
                d.textures.push_back(renderer.material_texture(image->width, image->height, image->mips.front()));
            }
        }
        d.slots.push_back(it->second);
    }
}

PortableFoliage::~PortableFoliage() = default;

void PortableFoliage::set_reach(float units) {
    auto& d = *data_;
    const float reach = std::isnan(units) ? kFloraReach : std::clamp(units, kFloraReach, kMaxFloraReach);
    if (d.view.reach == reach) return;
    d.view.reach = reach;
    d.growth.regrow([](std::uint32_t) { return true; });
}

void PortableFoliage::set_density(float share) {
    auto& d = *data_;
    const float density = std::isnan(share) ? 1.0f : std::clamp(share, kMinGrassDensity, kMaxGrassDensity);
    if (d.view.density == density) return;
    d.view.density = density;
    d.growth.regrow([](std::uint32_t) { return true; });
}

void PortableFoliage::set_meadow(bool enabled) {
    auto& d = *data_;
    if (d.view.meadow == enabled) return;
    d.view.meadow = enabled;
    d.growth.regrow([](std::uint32_t) { return true; });
}

void PortableFoliage::set_distant(bool show) {
    auto& d = *data_;
    if (d.view.distant == show) return;
    d.view.distant = show;
    if (auto& grower = d.flora.grower)
        d.growth.regrow([&](std::uint32_t t) { return grower->has_land(t); });
}

void PortableFoliage::set_cover(CoverSource source) { data_->cover = std::move(source); }

void PortableFoliage::regrow(glm::vec2 lo, glm::vec2 hi) {
    const auto& flora = data_->flora;
    data_->growth.regrow([&](std::uint32_t t) {
        const auto a = flora.tiles[t].min - assets::kFloraCoverMargin;
        const auto b = flora.tiles[t].min + flora.tile_size + assets::kFloraCoverMargin;
        return a.x <= hi.x && a.y <= hi.y && b.x >= lo.x && b.y >= lo.y;
    });
}

void PortableFoliage::wait_idle() { data_->growth.wait_idle(); }

void PortableFoliage::prewarm(const glm::mat4& view_projection, const glm::vec3& camera) {
    auto& d = *data_;
    if (!d.usable(camera)) return;
    d.view.camera = camera;
    // Recheck the budget and camera once after collecting the last jobs. They
    // may have started at another position, or pushed a farther tile out.
    bool settled = false;
    for (;;) {
        d.update(true);
        if (d.growth.growing_count()) {
            settled = false;
            d.growth.wait_idle();
        } else if (settled) break;
        else settled = true;
    }
    const auto frustum = frustum_from(view_projection);
    for (const auto& entry : d.nearby) d.prepare(entry.second, frustum, nullptr);
}

std::uint32_t PortableFoliage::append(std::vector<rhi::Draw>& draws, const glm::mat4& view_projection,
                                     const glm::vec3& camera) {
    auto& d = *data_;
    d.draw_bounds.clear();
    if (!d.usable(camera)) return 0;
    d.view.camera = camera;
    d.update();
    const auto frustum = frustum_from(view_projection);
    std::uint32_t count = 0;
    UploadBudget budget;
    for (const auto& entry : d.nearby) {
        auto* visible = d.prepare(entry.second, frustum, &budget);
        if (!visible) continue;
        auto& mesh = *visible;
        for (const auto& batch : mesh.batches) {
            // Use the actual resident mesh. A replacement can still be waiting for upload.
            d.draw_bounds.push_back(mesh.bounds);
            auto& draw = draws.emplace_back();
            draw.vertices = mesh.vb;
            draw.indices = mesh.ib;
            draw.texture = d.textures[batch.slot == kLawn ? 0 : batch.slot];
            draw.first_index = batch.first;
            draw.index_count = batch.count;
            draw.blend = batch.slot == kLawn ? rhi::Blend::Opaque : rhi::Blend::Cutout;
            // rhi_foliage.glsl reads this alongside the current wind in
            // light[0..3] and the scene time in light[4], set during compose.
            draw.light[5] = batch.slot == kLawn ? (mesh.meadow ? 2.0f : 1.0f) : -1.0f;
            draw.light[15] = 5;
            std::copy_n(glm::value_ptr(view_projection), 16, draw.transform);
        }
        count += mesh.plants;
    }
    return count;
}

std::span<const Box> PortableFoliage::draw_bounds() const { return data_->draw_bounds; }

} // namespace hailstone::render
