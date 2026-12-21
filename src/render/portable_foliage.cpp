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

    void vertex(glm::vec3 p, glm::vec2 uv, glm::vec3 tint) {
        if (vertices.empty()) bounds = {p, p};
        else {
            bounds.min = glm::min(bounds.min, p);
            bounds.max = glm::max(bounds.max, p);
        }
        auto byte = [](float c) { return static_cast<std::uint8_t>(std::clamp(c, 0.0f, 255.0f) + 0.5f); };
        vertices.push_back({p.x, p.y, p.z, uv.x, uv.y, byte(tint.r), byte(tint.g), byte(tint.b), 255, 0, 0, 1, 1});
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
    const glm::vec3 tint = def.inherit_vertex_color ? color(p.color) * (255.0f / 128.0f) : glm::vec3(255);
    const int quarter = std::clamp(def.texture_index, 0, 3);
    const glm::vec2 uv = def.quad_texture ? glm::vec2(quarter & 1, quarter >> 1) * 0.5f : glm::vec2(0);
    const float side = def.quad_texture ? 0.5f : 1.0f;
    const float angle = glm::radians(p.rotation);
    glm::vec3 across = glm::vec3(std::cos(angle), std::sin(angle), 0) * (p.width * fade * 0.5f);
    const glm::vec3 top = p.position + glm::vec3(0, 0, p.height * fade);
    for (int i = 0; i < (def.cross ? 2 : 1); ++i) {
        const auto v = static_cast<std::uint32_t>(mesh.vertices.size());
        mesh.vertex(p.position - across, uv + glm::vec2(0, side), tint);
        mesh.vertex(p.position + across, uv + glm::vec2(side), tint);
        mesh.vertex(top + across, uv + glm::vec2(side, 0), tint);
        mesh.vertex(top - across, uv, tint);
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

void lawn(Mesh& mesh, std::vector<std::uint32_t>& indices, const assets::FloraInstance& p,
          float distance, float density, float fade) {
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
    const auto g = glm::vec2(p.position) * 0.011f;
    const float comb = std::sin(g.x + std::sin(g.y * 1.7f) * 1.3f) * 1.6f +
                       std::sin(g.y * 0.8f - g.x * 0.6f + 2.0f) * 1.2f;
    // Static single-triangle blades, as in the most distant lawn draw. No wind or footsteps.
    for (std::uint32_t i = 0; static_cast<float>(i) < blades && mesh.vertices.size() + 3 <= kTileVertices; ++i) {
        auto state = mix_bits(seed ^ i * 83492791u);
        if (fractions(mix_bits(state ^ 0x5bd1e995u)).x >= cover) continue;
        auto next = [&] {
            state = mix_bits(state + 0x9e3779b9u);
            return fractions(state).x;
        };
        const float blade = static_cast<float>(i);
        auto offset = (glm::fract(shift + blade * glm::vec2(0.7548776662f, 0.5698402910f)) - 0.5f) * side;
        offset += (fractions(mix_bits(state ^ 0xac9be31du)) - 0.5f) *
                  glm::min(glm::vec2(0.18f * side), side - 2.0f * glm::abs(offset));
        const auto root = p.position + glm::vec3(offset, glm::dot(offset, p.slope));
        const float height = p.height * fade * (0.85f + 0.25f * next()) * glm::smoothstep(0.0f, 1.0f, blades - blade);
        const float turn = comb + (next() - 0.5f) * 2.7f;
        const float facing = next() * 6.2831853f;
        const float lean = height * (0.4f + 0.25f * next());
        const auto across = glm::vec3(std::cos(facing), std::sin(facing), 0) * (width * (0.4f + 0.2f * next()));
        const auto tip = root + glm::vec3(lean * std::cos(turn), lean * std::sin(turn), height);
        const float shade = 0.94f + 0.12f * next();
        const auto v = static_cast<std::uint32_t>(mesh.vertices.size());
        mesh.vertex(root - across, glm::vec2(0), ground * (0.65f * shade));
        mesh.vertex(root + across, glm::vec2(0), ground * (0.65f * shade));
        mesh.vertex(tip, glm::vec2(0), ground * glm::vec3(1.2f, 1.18f, 1.04f) * shade);
        indices.insert(indices.end(), {v, v + 1, v + 2});
    }
}

struct View {
    glm::vec3 camera;
    float reach, density;
    bool distant;
};

Grown grow(const assets::ZoneFlora& flora, std::span<const std::size_t> slots,
           std::uint32_t t, const assets::FloraCover& cover, const View& view) {
    auto mesh = std::make_shared<Mesh>();
    mesh->eye = view.camera;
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

    std::array<std::vector<std::uint32_t>, kTextures + 1> by_texture;
    for (std::uint32_t j = 0; j < plants.size() && mesh->vertices.size() + 8 <= kTileVertices; ++j) {
        const auto& p = plants[j];
        const float distance = glm::distance(view.camera, p.position);
        if (!(distance < view.reach) || !(p.width > 0 && p.height > 0) ||
            !std::isfinite(p.width) || !std::isfinite(p.height) || !std::isfinite(p.rotation)) continue;
        float fade = std::min(1.0f, (view.reach - distance) / (view.reach * 0.2f));
        const auto start = mesh->vertices.size();
        if (p.definition == assets::kLawnDefinition) {
            lawn(*mesh, by_texture[kLawn], p, distance, view.density, fade);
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
    View view{glm::vec3(0), kFloraReach, 1.0f, false};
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
            draw.light[15] = 5;
            std::copy_n(glm::value_ptr(view_projection), 16, draw.transform);
        }
        count += mesh.plants;
    }
    return count;
}

std::span<const Box> PortableFoliage::draw_bounds() const { return data_->draw_bounds; }

} // namespace hailstone::render
