#include "render/portable_sky.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "assets/sky.h"
#include "assets/texture_overrides.h"
#include "core/game_dir.h"
#include "game/cloud_patches.h"
#include "render/renderer.h"

namespace hailstone::render {
namespace {

constexpr auto kBody = static_cast<std::uint8_t>(assets::kSkyColors);
constexpr std::size_t kCloudVertices = 16384; // Same geometry budget as SkyRenderer.
enum class Layer { Dome, Bodies, Clouds };
using Color = std::array<std::uint8_t, 3>;
using Palette = std::array<Color, assets::kSkyColors + 1>;

std::uint8_t channel(float value) {
    return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
}

Palette colors(float level, float storm) {
    Palette result{};
    // Apply the storm's greyer skylight and dimmer direct light as in render::apply_storm.
    for (int i = 0; i < assets::kSkyColors; ++i) {
        const auto color = assets::sky_color(level, i);
        const auto grey = glm::vec3(glm::dot(color, glm::vec3(0.2126f, 0.7152f, 0.0722f)));
        const auto tint = glm::mix(color, grey * 0.8f, 0.6f * storm);
        result[static_cast<std::size_t>(i)] = {channel(tint.r), channel(tint.g), channel(tint.b)};
    }
    result[kBody].fill(channel(1.0f - 0.7f * storm));
    return result;
}

struct Method {
    rhi::Blend blend;
    std::uint8_t opacity;
};

// The same legacy render-method table and layer fallbacks as SkyRenderer (docs/formats/sky.md).
Method method(const assets::Material& material, Layer layer) {
    if (material.raw_render_method == 0x8000000du) return {rhi::Blend::Opaque, 255};
    if (material.raw_render_method == 0x8000000fu) return {rhi::Blend::Alpha, 128};
    if (layer == Layer::Dome) return {rhi::Blend::Opaque, 255};
    if (layer == Layer::Bodies || material.blend == assets::BlendMode::Additive) return {rhi::Blend::Additive, 255};
    if (material.blend == assets::BlendMode::Transparent25) return {rhi::Blend::Alpha, 64};
    if (material.blend == assets::BlendMode::Transparent75) return {rhi::Blend::Alpha, 191};
    return {rhi::Blend::Alpha, 128};
}

struct Batch {
    std::uint32_t first, count;
    rhi::Texture texture;
    rhi::Blend blend;
    Layer layer;
};

struct Clouds {
    game::CloudLayer layer;
    rhi::Texture texture;
};

rhi::Buffer sequential_indices(Renderer& renderer, std::size_t count) {
    std::vector<std::uint32_t> indices(count);
    std::iota(indices.begin(), indices.end(), 0u);
    return renderer.indices(indices);
}

void draw(std::vector<rhi::Draw>& draws, const Batch& batch, rhi::Buffer vertices, rhi::Buffer indices,
          const glm::mat4& matrix) {
    auto& out = draws.emplace_back();
    out.vertices = vertices;
    out.indices = indices;
    out.first_index = batch.first;
    out.index_count = batch.count;
    out.blend = batch.blend;
    out.texture = batch.texture;
    std::copy_n(glm::value_ptr(matrix), 16, out.transform);
}

} // namespace

struct PortableSky::Data {
    explicit Data(Renderer& owner) : renderer(owner) {}
    ~Data() {
        renderer.release(vertices);
        renderer.release(indices);
        renderer.release(atmosphere);
        renderer.release(cube);
        renderer.release(white);
        renderer.release(patches);
        renderer.release(patch_indices);
        for (const auto& entry : textures) renderer.release(entry.second);
    }

    Renderer& renderer;
    std::map<std::tuple<std::string, bool, bool>, rhi::Texture> textures;
    std::vector<rhi::Vertex> mesh, cloud_vertices;
    std::vector<std::uint8_t> entries;
    std::vector<Batch> batches, cloud_batches;
    std::vector<Clouds> clouds;
    rhi::Buffer vertices, indices, patches, patch_indices;
    rhi::Buffer atmosphere, cube;
    rhi::Texture white;
    std::size_t patch_index_count = 0;
    Palette last{};
    float time_scale = 1.0f;
    int sky_index = 0;
    double previous = -1.0;

    rhi::Texture texture(const assets::Sky& sky, const assets::Material& material, rhi::Blend blend) {
        const std::string name = material.frames.empty() ? std::string{} : material.frames.front();
        const bool masked = material.blend == assets::BlendMode::Masked;
        const bool alpha = blend == rhi::Blend::Alpha;
        auto [it, added] = textures.try_emplace(std::make_tuple(name, masked, alpha));
        if (added) {
            std::optional<assets::Image> image;
            if (!name.empty())
                image = assets::decode_game_texture(name, sky.read_file(name),
                    {.palette_index0_transparent = masked, .wld_bmp_rows = true, .reads_alpha = alpha});
            if (image && !image->mips.empty()) {
                if (image->format != assets::PixelFormat::RGBA8) *image = assets::to_rgba8(*image);
                // The classic sun and moon add their whole colour. The renderer multiplies by alpha.
                if (!alpha) assets::make_opaque(*image);
                it->second = renderer.texture(image->width, image->height, image->mips.front());
            } else {
                constexpr std::uint32_t pixel = 0xffffffffu;
                it->second = renderer.texture(1, 1, std::as_bytes(std::span(&pixel, 1)));
            }
        }
        return it->second;
    }

    void add(const assets::Sky& sky, const assets::Mesh& source, std::span<const std::uint8_t> table, Layer layer) {
        for (const auto& part : source.parts) {
            if (!part.index_count || part.index_count % 3 || part.material >= source.materials.size() ||
                std::uint64_t{part.first_index} + part.index_count > source.indices.size()) continue;
            const auto& material = source.materials[part.material];
            if (material.blend == assets::BlendMode::Invisible) continue;
            const auto state = method(material, layer);
            const auto first = mesh.size();
            if (first > std::numeric_limits<std::uint32_t>::max() - part.index_count)
                throw std::runtime_error("Sky exceeds renderer buffer limit");
            for (std::size_t i = 0; i < part.index_count; i += 3) {
                const auto* tri = source.indices.data() + part.first_index + i;
                if (std::max({tri[0], tri[1], tri[2]}) >= source.vertices.size()) continue;
                for (unsigned k = 0; k < 3; ++k) {
                    const auto index = tri[k];
                    const auto& v = source.vertices[index];
                    mesh.push_back({v.position.x, v.position.y, v.position.z, v.uv.x, v.uv.y, 0, 0, 0, state.opacity});
                    const auto entry = index < table.size() ? table[index] : assets::sky_color_entry(v.position.z);
                    entries.push_back(layer == Layer::Bodies ? kBody : std::min<std::uint8_t>(entry, kBody - 1));
                }
            }
            if (first != mesh.size())
                batches.push_back({static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(mesh.size() - first),
                                   texture(sky, material, state.blend), state.blend, layer});
        }
    }

    void load_clouds(const GameDir& folder, std::string_view zone) {
        for (const auto& def : assets::load_zone_clouds(folder, zone)) {
            const auto path = "Resources/Sky/Cloud-" + def.texture + ".dds";
            auto& handle = textures[{path, false, true}];
            if (!handle.id) {
                const auto file = folder.read(path);
                if (!file) continue;
                auto image = assets::decode_texture(*file);
                if (!image || image->mips.empty()) continue;
                if (image->format != assets::PixelFormat::RGBA8) *image = assets::to_rgba8(*image);
                handle = renderer.texture(image->width, image->height, image->mips.front());
            }
            // Keep the same deterministic fill and motion as the classic sky's cloud patches.
            auto random = [seed = 1u]() mutable {
                seed = seed * 214013u + 2531011u;
                return static_cast<int>((seed >> 16) & 0x7fff);
            };
            clouds.push_back({game::CloudLayer(def, random), handle});
            clouds.back().layer.fill();
        }
    }

    void append_clouds(std::vector<rhi::Draw>& draws, const glm::mat4& vp, double seconds, float brightness) {
        if (clouds.empty()) return;
        const auto elapsed = previous < 0 ? 0.001 : seconds - previous;
        previous = seconds;
        const auto ms = static_cast<float>(elapsed * 1000.0) * time_scale;
        const auto light = channel(brightness);
        cloud_vertices.clear();
        cloud_batches.clear();
        for (auto& c : clouds) {
            c.layer.update(ms > 0 ? ms : 1.0f);
            const auto& def = c.layer.definition();
            const int nx = std::clamp(def.subdivision_x, 1, 16);
            const int ny = std::clamp(def.subdivision_y, 1, 16);
            const auto first = cloud_vertices.size();
            for (const auto& patch : c.layer.patches()) {
                if (cloud_vertices.size() + static_cast<std::size_t>(nx * ny * 6) > kCloudVertices) break;
                // The patch grid in docs/formats/sky.md. Orbit around +Y, offset off the orbit, then spin.
                const auto orientation = glm::rotate(glm::mat4(1), -patch.angle, glm::vec3(0, 1, 0));
                const auto tilted = glm::rotate(orientation, -patch.offset, glm::vec3(1, 0, 0));
                const auto axes = glm::mat3(glm::rotate(tilted, patch.rotation, glm::vec3(0, 0, 1)));
                const auto alpha = channel(game::CloudLayer::opacity(patch));
                auto emit = [&](int x, int y) {
                    const auto u = static_cast<float>(x) / static_cast<float>(nx);
                    const auto v = static_cast<float>(y) / static_cast<float>(ny);
                    const glm::vec3 dir((2 * u - 1) * patch.size_x, (2 * v - 1) * patch.size_y, 1);
                    const auto p = axes * glm::normalize(dir);
                    cloud_vertices.push_back({p.x, p.y, p.z, u, v, light, light, light, alpha});
                };
                for (int y = 0; y < ny; ++y) {
                    for (int x = 0; x < nx; ++x) {
                        emit(x, y); emit(x + 1, y); emit(x + 1, y + 1);
                        emit(x, y); emit(x + 1, y + 1); emit(x, y + 1);
                    }
                }
            }
            if (first != cloud_vertices.size())
                cloud_batches.push_back({static_cast<std::uint32_t>(first),
                                         static_cast<std::uint32_t>(cloud_vertices.size() - first),
                                         c.texture, rhi::Blend::Alpha, Layer::Clouds});
        }
        renderer.release(std::exchange(patches, {}));
        if (cloud_vertices.empty()) return;
        if (cloud_vertices.size() > patch_index_count) {
            renderer.release(std::exchange(patch_indices, sequential_indices(renderer, cloud_vertices.size())));
            patch_index_count = cloud_vertices.size();
        }
        patches = renderer.vertices(cloud_vertices);
        for (const auto& batch : cloud_batches) draw(draws, batch, patches, patch_indices, vp);
    }
};

PortableSky::PortableSky(Renderer& renderer, const assets::Sky& sky, const GameDir* game, std::string_view zone)
    : data_(std::make_unique<Data>(renderer)) {
    auto& d = *data_;
    d.sky_index = sky.index;
    if (sky.dome) d.add(sky, sky.dome->mesh, sky.dome->color_entry, Layer::Dome);
    if (sky.bodies) d.add(sky, *sky.bodies, {}, Layer::Bodies);
    if (sky.clouds) d.add(sky, sky.clouds->mesh, sky.clouds->color_entry, Layer::Clouds);
    if (game) d.load_clouds(*game, zone);
    if (!d.mesh.empty()) d.indices = sequential_indices(renderer, d.mesh.size());
}

PortableSky::~PortableSky() = default;
int PortableSky::sky_index() const { return data_->sky_index; }
void PortableSky::set_time_scale(float scale) { data_->time_scale = scale; }

void PortableSky::append(std::vector<rhi::Draw>& draws, const glm::mat4& projection, const glm::mat4& view,
                         float hour, double seconds, float storm, bool modern) {
    auto& d = *data_;
    // Sky vertices describe directions. Pin clip z to w at the far plane.
    auto vp = projection * glm::mat4(glm::mat3(view));
    for (int i = 0; i < 4; ++i) vp[i][2] = vp[i][3];
    if (modern) {
        // One closed cube covers the entire field of view, even in zones
        // whose original dome has holes or only a few cloud sprites.
        if (!d.atmosphere.id) {
            std::array<rhi::Vertex, 8> corners{};
            for (unsigned i = 0; i < corners.size(); ++i)
                corners[i] = {i & 1 ? 1.0f : -1.0f, i & 2 ? 1.0f : -1.0f, i & 4 ? 1.0f : -1.0f,
                              0, 0, 255, 255, 255, 255};
            constexpr std::array<std::uint32_t, 36> cube{
                0,1,2, 1,2,3, 4,5,6, 5,6,7, 0,1,4, 1,4,5, 2,3,6, 3,6,7, 0,2,4, 2,4,6, 1,3,5, 3,5,7};
            const std::uint32_t white = 0xffffffff;
            d.white = d.renderer.texture(1, 1, std::as_bytes(std::span(&white, 1)));
            d.cube = d.renderer.indices(cube);
            d.atmosphere = d.renderer.vertices(corners);
        }
        draw(draws, {0, 36, d.white, rhi::Blend::Opaque, Layer::Dome}, d.atmosphere, d.cube, vp);
        draws.back().light[15] = 7.0f;
        return;
    }
    if (!d.indices.id && d.clouds.empty()) return;
    const auto first = draws.size();
    const auto level = assets::sky_level(hour);
    const auto palette = colors(level, std::clamp(storm, 0.0f, 1.0f));
    if (!d.mesh.empty() && (!d.vertices.id || palette != d.last)) {
        for (std::size_t i = 0; i < d.mesh.size(); ++i) {
            const auto& rgb = palette[d.entries[i]];
            auto& v = d.mesh[i];
            v.r = rgb[0]; v.g = rgb[1]; v.b = rgb[2];
        }
        d.renderer.release(std::exchange(d.vertices, d.renderer.vertices(d.mesh)));
        d.last = palette;
    }

    const float heading = assets::sky_sweep_heading(hour) + 256.0f;
    const auto bodies = glm::rotate(vp, -heading * std::numbers::pi_v<float> / 256.0f, glm::vec3(1, 0, 0));
    for (const auto& batch : d.batches)
        draw(draws, batch, d.vertices, d.indices, batch.layer == Layer::Bodies ? bodies : vp);
    d.append_clouds(draws, vp, seconds, 0.3f + 0.7f * assets::sky_light_level(level));
    // Each layer a few depth steps nearer than the one before (still behind everything short of the far plane), so
    // the later one covers it for certain. All at the far plane, they drew over each other on ties: the depth
    // interpolated across a triangle lands a step either side of 1 here and there, so a cloud layer lost stair-stepped
    // pieces to the dome under it that moved with the view (the Direct3D 12 module tests less-or-equal).
    constexpr float kLayerStep = 4.0e-7f; // about seven float steps below 1
    for (std::size_t i = first; i < draws.size(); ++i) {
        const float scale = 1.0f - kLayerStep * static_cast<float>(i - first + 1);
        auto* t = draws[i].transform;
        for (int c = 0; c < 16; c += 4) t[c + 2] = t[c + 3] * scale;
    }
}

} // namespace hailstone::render
