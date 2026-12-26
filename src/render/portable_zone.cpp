#include "render/portable_zone.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>

#include <glm/gtc/type_ptr.hpp>

#include "assets/ground_refine.h"
#include "assets/texture_overrides.h"
#include "assets/zone.h"
#include "assets/zone_fires.h"
#include "core/log.h"
#include "game/scene_light.h"
#include "render/camera.h"
#include "render/culling.h"
#include "render/material_state.h"
#include "render/renderer.h"
#include "render/portable_zone_gpu.h"
#include "render/zone_liquid.h"

namespace hailstone::render {

glm::mat4 scene_projection(const FlyCamera& camera, int width, int height, float far_plane) {
    auto projection = camera.projection(width, height, far_plane);
    projection[2][2] = projection[2][3] - projection[2][2];
    projection[3][2] = -projection[3][2];
    return projection;
}

namespace {

using TextureKey = std::tuple<std::string, bool, bool>;
struct Material {
    rhi::Blend blend{};
    std::vector<rhi::Texture> frames;
    std::uint32_t delay = 0;
    bool flame = false;
};
struct Batch {
    std::size_t material;
    std::uint32_t first, count;
    Box box;
    float kind;
};
struct Pending {
    const Batch* batch;
    float distance;
};

std::uint32_t count32(std::size_t n) {
    if (n > std::numeric_limits<std::uint32_t>::max()) throw std::runtime_error("Zone exceeds renderer buffer limit");
    return static_cast<std::uint32_t>(n);
}

rhi::Blend blend_for(const MaterialState& state) {
    if (state.pass == 2) return rhi::Blend::Additive;
    if (state.pass == 1) return rhi::Blend::Alpha;
    return state.alpha_ref > 0 ? rhi::Blend::Cutout : rhi::Blend::Opaque;
}

} // namespace

struct PortableZone::Data {
    explicit Data(Renderer& owner) : renderer(owner) {}
    ~Data() {
        renderer.release(vertices);
        renderer.release(indices);
        for (const auto& [key, texture] : textures) {
            (void)key;
            renderer.release(texture);
        }
        renderer.release(white);
    }

    Renderer& renderer;
    rhi::Buffer vertices, indices;
    rhi::Texture white;
    std::map<TextureKey, rhi::Texture> textures;
    std::vector<Material> materials;
    std::vector<Batch> batches;
    std::vector<Box> water;
    std::vector<Pending> translucent;
    std::array<float, 16> light{};
    std::size_t missing = 0;

    rhi::Texture texture(const assets::Zone& zone, const std::string& name, const MaterialState& state) {
        if (name.empty()) return white;
        const bool opaque = state.alpha_unused() || state.pass == 2;
        auto [it, created] = textures.try_emplace({name, state.masked_texture, opaque});
        if (created) {
            auto image = assets::decode_game_texture(name, zone.read_file(name),
                {.palette_index0_transparent = state.masked_texture, .wld_bmp_rows = true, .reads_alpha = !opaque},
                nullptr, zone.name);
            if (image && !image->mips.empty()) {
                if (image->format != assets::PixelFormat::RGBA8) *image = assets::to_rgba8(*image);
                auto& pixels = image->mips.front();
                if (opaque) {
                    for (std::size_t i = 3; i < pixels.size(); i += 4) pixels[i] = std::byte{255};
                }
                it->second = renderer.material_texture(image->width, image->height, pixels);
            } else ++missing;
        }
        return it->second.id ? it->second : white;
    }
};

PortableZone::PortableZone(Renderer& renderer, const assets::Zone& zone, const ZoneRenderOptions* gpu)
    : data_(std::make_unique<Data>(renderer)) {
    auto& d = *data_;
    if (gpu && renderer.draws_zone()) {
        gpu_ = make_gpu(renderer, zone, *gpu);
        if (gpu_) return;
    }
    const std::uint32_t white = 0xffffffff;
    d.white = renderer.texture(1, 1, std::as_bytes(std::span(&white, 1)));
    std::vector<rhi::Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::map<const assets::Material*, std::size_t> materials;
    // Vertices shared by adjacent triangles need uploading just once per material part.
    constexpr auto unused = std::numeric_limits<std::uint32_t>::max();
    std::vector<std::uint32_t> remap;
    std::vector<std::uint32_t> used;
    auto add = [&](const assets::Mesh& mesh, const glm::mat4& transform, std::span<const std::uint32_t> tint,
                   std::span<const std::uint8_t> liquids = {}) {
        const glm::mat3 linear(transform);
        const glm::mat3 normal_matrix = std::abs(glm::determinant(linear)) > 1e-12f
            ? glm::transpose(glm::inverse(linear)) : glm::mat3(1.0f);
        remap.assign(mesh.vertices.size(), unused);
        for (const auto& part : mesh.parts) {
            if (!part.index_count || part.material >= mesh.materials.size() || part.lod_near > 0 ||
                std::uint64_t(part.first_index) + part.index_count > mesh.indices.size()) continue;
            const auto& m = mesh.materials[part.material];
            const auto state = material_state(m);
            if (!state.draw || m.blend == assets::BlendMode::Invisible || m.effect.empty_overlay) continue;
            const auto [it, inserted] = materials.try_emplace(&m, d.materials.size());
            if (inserted) {
                Material material{blend_for(state), {}, m.frame_delay_ms};
                material.flame = assets::flame_material_hue(m) != assets::FlameHue::None;
                for (const auto& name : m.frames) material.frames.push_back(d.texture(zone, name, state));
                if (material.frames.empty()) material.frames.push_back(d.white);
                d.materials.push_back(std::move(material));
            }

            auto first = count32(indices.size());
            float kind = 0;
            auto flush = [&](const Box& bounds) {
                const auto end = count32(indices.size());
                if (end == first) return;
                d.batches.push_back({it->second, first, end - first, bounds, kind});
                if (kind == 3 && bounds.max.z - bounds.min.z < 0.5f) d.water.push_back(bounds);
                first = end;
            };
            Box box{};
            used.clear();
            for (std::size_t j = 0; j + 2 < part.index_count; j += 3) {
                const auto* triangle = mesh.indices.data() + part.first_index + j;
                if (std::max({triangle[0], triangle[1], triangle[2]}) >= mesh.vertices.size() ||
                    triangle[0] == triangle[1] || triangle[1] == triangle[2] || triangle[0] == triangle[2]) continue;
                std::array<glm::vec3, 3> world{};
                bool valid = true;
                for (unsigned k = 0; k < 3; ++k) {
                    const auto i = triangle[k];
                    if (remap[i] != unused) continue;
                    world[k] = glm::vec3(transform * glm::vec4(mesh.vertices[i].position, 1.0f));
                    const auto& p = world[k];
                    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) valid = false;
                }
                if (!valid) continue;
                const auto index = (part.first_index + j) / 3;
                const auto liquid = index < liquids.size() ? liquids[index] : 0;
                const float surface = m.eqg_shader == assets::EqgShader::Water || liquid == kLiquidWater ? 3.0f :
                    liquid == kLiquidLava ? 9.0f : state.pass == 2 ? 6.0f : state.lit ? 2.0f : 1.0f;
                if (surface != kind) {
                    flush(box);
                    kind = surface;
                }
                for (unsigned k = 0; k < 3; ++k) {
                    const auto i = triangle[k];
                    if (remap[i] != unused) {
                        const auto& v = vertices[remap[i]];
                        const glm::vec3 p(v.x, v.y, v.z);
                        if (first == indices.size()) box = {p, p};
                        box.min = glm::min(box.min, p);
                        box.max = glm::max(box.max, p);
                        indices.push_back(remap[i]);
                        continue;
                    }
                    const auto& v = mesh.vertices[i];
                    const auto pos = world[k];
                    if (first == indices.size()) box = {pos, pos};
                    box.min = glm::min(box.min, pos);
                    box.max = glm::max(box.max, pos);
                    const auto rgba = !state.lit ? 0xffffffffu : (i < tint.size() ? tint[i] : v.color);
                    remap[i] = count32(vertices.size());
                    used.push_back(i);
                    indices.push_back(remap[i]);
                    glm::vec3 n = normal_matrix * v.normal;
                    const float length = glm::length(n);
                    n = std::isfinite(length) && length > 0 ? n / length : glm::vec3(0, 0, 1);
                    vertices.push_back({pos.x, pos.y, pos.z, v.uv.x, v.uv.y, static_cast<std::uint8_t>(rgba),
                        static_cast<std::uint8_t>(rgba >> 8), static_cast<std::uint8_t>(rgba >> 16),
                        static_cast<std::uint8_t>(std::round(255.0f * state.opacity)),
                        n.x, n.y, n.z, static_cast<float>(rgba >> 24) / 255.0f});
                }
            }
            for (auto index : used) remap[index] = unused;
            flush(box);
        }
    };
    const auto liquids = classic_liquid_triangles(zone);
    assets::require_drawn_ground(zone); // never the flat terrain in place of a freed smoothed one
    const bool refined = !zone.draw_terrain.empty();
    const auto& terrain = refined ? zone.draw_terrain : zone.terrain;
    for (std::size_t i = 0; i < terrain.size(); ++i) {
        if (!refined) {
            add(terrain[i], glm::mat4(1.0f), {}, liquids[i]);
            continue;
        }
        std::vector<std::uint8_t> remapped;
        if (i < liquids.size() && i < zone.draw_terrain_source.size()) {
            for (auto source : zone.draw_terrain_source[i])
                remapped.push_back(source < liquids[i].size() ? liquids[i][source] : 0);
        }
        add(terrain[i], glm::mat4(1.0f), {}, remapped);
    }
    for (const auto& p : zone.placements) {
        if (auto override_mesh = zone.draw_objects.find(p.actor); override_mesh != zone.draw_objects.end())
            add(override_mesh->second, p.transform, p.vertex_colors);
        else if (auto mesh = zone.objects.find(p.actor); mesh != zone.objects.end())
            add(mesh->second, p.transform, p.vertex_colors);
    }
    // Group opaque draws by texture once, leaving blended draws to the view-dependent sort.
    std::stable_sort(d.batches.begin(), d.batches.end(), [&](const Batch& a, const Batch& b) {
        const auto& x = d.materials[a.material];
        const auto& y = d.materials[b.material];
        return std::tie(x.blend, x.frames[0].id) < std::tie(y.blend, y.frames[0].id);
    });
    if (!indices.empty()) {
        // Pack adjacent material ranges together. Individual boxes still cull independently,
        // but visible neighbours can be submitted as one draw without streaming new indices.
        count32(indices.size());
        std::vector<std::uint32_t> packed;
        packed.reserve(indices.size());
        for (auto& batch : d.batches) {
            const auto first = indices.begin() + batch.first;
            batch.first = count32(packed.size());
            packed.insert(packed.end(), first, first + batch.count);
        }
        d.vertices = renderer.vertices(vertices);
        d.indices = renderer.indices(packed);
    }
    log::info("Renderer {} loaded {} triangles, {} batches, {} textures ({} missing)", renderer.name(),
              indices.size() / 3, d.batches.size(), d.textures.size(), d.missing);
}
PortableZone::~PortableZone() = default;

void PortableZone::set_scene_light(const game::SceneLight& s) {
    if (gpu_) gpu_scene_light(*gpu_, s);
    data_->light = {s.ambient.x, s.ambient.y, s.ambient.z, s.direction.x,
                    s.special_ambient.x, s.special_ambient.y, s.special_ambient.z, s.direction.y,
                    s.bounce.x, s.bounce.y, s.bounce.z, s.direction.z,
                    s.directional.x, s.directional.y, s.directional.z, 0.0f};
}

void PortableZone::set_distant(bool show) {
    if (gpu_) gpu_->distant = show;
}

std::shared_ptr<const HorizonBuild> PortableZone::horizon_build() const {
    return gpu_ ? gpu_->build.horizon_build : nullptr;
}

std::optional<float> PortableZone::water_height(const glm::mat4& vp, const glm::vec3& eye) const {
    if (gpu_) return gpu_water_height(*gpu_, vp, eye);
    const auto volume = frustum_from(vp);
    std::optional<float> height;
    float best = 0;
    for (const auto& box : data_->water) {
        if (eye.z <= box.max.z || !box_in_frustum(volume, box)) continue;
        const auto distance = glm::clamp(eye, box.min, box.max) - eye;
        const auto area = box.max - box.min;
        const float score = area.x * area.y / (1.0f + glm::dot(distance, distance));
        if (score > best) {
            height = (box.max.z + box.min.z) * 0.5f;
            best = score;
        }
    }
    return height;
}

void PortableZone::append(std::vector<rhi::Draw>& draws, const glm::mat4& vp, const glm::vec3& eye,
                          std::uint64_t time_ms, ScenePass pass) {
    if (gpu_) return; // drawn by the module (finish)
    auto& d = *data_;
    const auto volume = frustum_from(vp);
    d.translucent.clear();
    const auto begin = draws.size();
    auto draw = [&](const Batch& batch) {
        const auto& m = d.materials[batch.material];
        const float kind = pass == ScenePass::Classic ? 0.0f :
                           pass == ScenePass::Reflection ? batch.kind + 16.0f : batch.kind;
        const auto texture = m.frames[texture_frame(time_ms, m.delay, m.frames.size())];
        if (draws.size() > begin) {
            auto& last = draws.back();
            if (last.blend == m.blend && last.texture.id == texture.id && last.light[15] == kind &&
                last.first_index + last.index_count == batch.first) {
                last.index_count += batch.count;
                return;
            }
        }
        auto& out = draws.emplace_back();
        out.vertices = d.vertices;
        out.indices = d.indices;
        out.texture = texture;
        out.blend = m.blend;
        out.first_index = batch.first;
        out.index_count = batch.count;
        std::copy(d.light.begin(), d.light.end(), out.light);
        out.light[15] = kind;
        std::copy_n(glm::value_ptr(vp), 16, out.transform);
    };
    for (const auto& batch : d.batches) {
        if (pass != ScenePass::Classic && d.materials[batch.material].flame) continue;
        const bool secondary = pass == ScenePass::Reflection || pass == ScenePass::Shadow;
        if (secondary && batch.kind == 3.0f) continue;
        if (!box_in_frustum(volume, batch.box)) continue;
        const auto blend = d.materials[batch.material].blend;
        if (blend == rhi::Blend::Opaque || blend == rhi::Blend::Cutout) draw(batch);
        else if (!secondary) {
            const auto delta = (batch.box.min + batch.box.max) * 0.5f - eye;
            d.translucent.push_back({&batch, glm::dot(delta, delta)});
        }
    }
    std::sort(d.translucent.begin(), d.translucent.end(), [](const Pending& a, const Pending& b) {
        return a.distance > b.distance;
    });
    for (const auto& entry : d.translucent) draw(*entry.batch);
}

ShadowMotion PortableZone::shadow_casters_move(const Frustum& view, const glm::vec4& wind) const {
    return gpu_ ? gpu_->moving_casters.motion(view, wind) : ShadowMotion::Busy;
}

std::optional<bool> PortableZone::has_water() const {
    if (!gpu_) return std::nullopt;
    return !gpu_->water.empty();
}

bool PortableZone::set_shadow_time(double seconds) {
    if (!gpu_) return false;
    const auto before = gpu_->shadow_ms;
    gpu_->shadow_ms = static_cast<std::uint64_t>(std::max(0.0, seconds) * 1000.0);
    return std::any_of(gpu_->cutouts.begin(), gpu_->cutouts.end(),
                       [&](const ShadowCutout& cutout) { return cutout.changed(before, gpu_->shadow_ms); });
}

std::span<const std::vector<ShadowCutout>> PortableZone::lamp_cutouts() const {
    return gpu_ ? std::span<const std::vector<ShadowCutout>>(gpu_->lamp_cutouts)
                : std::span<const std::vector<ShadowCutout>>{};
}

std::span<const std::vector<PointShadowChunk>> PortableZone::lamp_moving() const {
    return gpu_ ? std::span<const std::vector<PointShadowChunk>>(gpu_->lamp_moving)
                : std::span<const std::vector<PointShadowChunk>>{};
}

const rhi::Zone* PortableZone::finish(const PortableZoneScene& scene) {
    return gpu_ ? gpu_finish(*gpu_, scene) : nullptr;
}

void PortableZone::refresh_lights(const assets::Zone& zone) {
    if (gpu_) gpu_light_grid(*gpu_, zone);
}

const ParticleLampGrid* PortableZone::particle_lamps(float strength) {
    if (!gpu_) return nullptr;
    auto& lamps = gpu_->build.particle_lamps;
    lamps.set_strength(strength);
    return lamps.grid.width ? &lamps : nullptr;
}

} // namespace hailstone::render
