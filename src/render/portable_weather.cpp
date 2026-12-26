#include "render/portable_weather.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <utility>

#include <glm/gtc/type_ptr.hpp>

#include "assets/texture_overrides.h"
#include "core/ascii_case.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "render/renderer.h"

namespace hailstone::render {
namespace {

constexpr float kNearest = 2.5f; // CRender's near cutoff (0x1007fd10), also WeatherRenderer::kNearest.
constexpr int kDotSteps = 4;
using Slots = std::array<std::size_t, kDotSteps + 1>;
using TextureKey = std::pair<std::string, int>;

int atlas_side(int frames) {
    return frames == 16 ? 4 : frames == 4 ? 2 : 1;
}

template<class Definition> TextureKey key(const Definition& def) {
    auto name = def.file;
    for (char& c : name) c = ascii_lower(c);
    return {std::move(name), def.orientation == 0 ? atlas_side(def.frames) : 0};
}

// precipitation.frag fades distant flakes to a soft dot. A material draw samples one texture,
// so bake the alpha ramp at quarter steps for each frame of a facing particle's atlas.
void fade_to_dot(std::vector<std::byte>& pixels, const assets::Image& image, int side, float fade) {
    const auto& rgba = image.mips.front();
    const float u = static_cast<float>(side) / static_cast<float>(image.width);
    const float v = static_cast<float>(side) / static_cast<float>(image.height);
    for (std::size_t y = 0; y < image.height; ++y) {
        const float dy = 2 * glm::fract((static_cast<float>(y) + 0.5f) * v) - 1;
        for (std::size_t x = 0; x < image.width; ++x) {
            const float dx = 2 * glm::fract((static_cast<float>(x) + 0.5f) * u) - 1;
            const float disc = std::max(0.0f, 1 - dx * dx - dy * dy);
            const auto offset = (y * image.width + x) * 4 + 3;
            const float alpha = std::to_integer<std::uint8_t>(rgba[offset]);
            pixels[offset] = static_cast<std::byte>(std::lround(glm::mix(alpha, 255.0f * disc * disc, fade)));
        }
    }
}

glm::vec3 unit_or_x(const glm::vec3& v) {
    const float len = glm::length(v);
    return len > 1e-4f ? v / len : glm::vec3(1, 0, 0);
}

struct View {
    glm::vec3 eye, forward, right, up;
    float pixel, light;
    const PrecipitationStyle& style;
    const RainBodies* bodies;
};

} // namespace

struct PortableWeather::State {
    explicit State(Renderer& owner) : renderer(owner) {}
    ~State() {
        renderer.release(vertices);
        renderer.release(indices);
        for (const auto& group : groups) renderer.release(group.texture);
    }

    struct Group {
        rhi::Texture texture;
        std::vector<rhi::Vertex> quads;
    };
    Renderer& renderer;
    rhi::Buffer vertices, indices;
    std::map<TextureKey, Slots> textures;
    std::vector<Group> groups;
    std::vector<Slots> falling, splashing;
    std::vector<rhi::Vertex> combined;

    void load(const GameDir& game, const TextureKey& name) {
        if (name.first.empty()) return;
        auto [it, added] = textures.try_emplace(name);
        if (!added) return;
        const auto file = name.first + ".dds";
        auto data = game.read("Resources/Precipitation/" + file);
        auto image = data ? assets::decode_game_texture(file, data) : std::nullopt;
        if (!image || image->mips.empty()) {
            log::warn("precipitation texture {} not found", file);
            return;
        }
        if (image->format != assets::PixelFormat::RGBA8) *image = assets::to_rgba8(*image);
        if (!image->width || !image->height || image->mips.empty() ||
            image->mips.front().size() != std::size_t{image->width} * image->height * 4) return;
        assets::remove_color_key(*image);
        auto pixels = image->mips.front();
        for (int i = 0; i <= (name.second ? kDotSteps : 0); ++i) {
            if (i) fade_to_dot(pixels, *image, name.second, static_cast<float>(i) / kDotSteps);
            it->second[i] = groups.size();
            auto& group = groups.emplace_back();
            group.texture = renderer.texture(image->width, image->height, pixels);
        }
    }

    template<class Definitions> void slots(const Definitions& definitions, std::vector<Slots>& out) const {
        out.resize(definitions.size());
        for (std::size_t i = 0; i < definitions.size(); ++i) {
            const auto it = textures.find(key(definitions[i]));
            out[i] = it != textures.end() ? it->second : Slots{};
        }
    }

    // Expand precipitation.vert's three orientations with the field's position and age.
    template<class Definition>
    void quad(const View& view, const game::PrecipitationParticle& p, const Definition& def, const Slots& slots_for_drop) {
        const float depth = glm::dot(p.position - view.eye, view.forward);
        if (depth <= kNearest) return;
        const bool drops = p.state == game::PrecipitationParticle::Falling;
        float shown = drops ? near_drop_fade(depth, view.style.near_from, view.style.near_to) : 1.0f;
        if (shown <= 0.0f) return;
        const float px = view.pixel * depth;
        float width = def.width, height = def.height;
        std::size_t step = 0;
        if (def.orientation == 0 && view.style.flake_pixels > 0.0f) {
            const float limit = view.style.dot_below;
            if (px > 0.0f && limit > 0.0f) {
                const float dot = 1.0f - glm::smoothstep(0.5f * limit, limit, std::max(width, height) / px);
                step = static_cast<std::size_t>(std::lround(dot * kDotSteps));
            }
            width = std::max(width, px * view.style.flake_pixels);
            height = std::max(height, px * view.style.flake_pixels);
        }
        if (def.orientation != 2) width = std::max(width, px * view.style.min_pixels);
        auto center = p.position;
        auto side = view.right;
        auto up = view.up;
        if (def.orientation == 1) {
            if (drops)
                height = std::max(height, p.speed * view.style.streak_seconds);
            up = glm::vec3(0, 0, 1);
            side = unit_or_x(glm::cross(up, glm::normalize(view.eye - p.position)));
            if (drops && view.bodies) {
                if (!view.bodies->clip(center, height)) return;
                shown *= view.bodies->in_front(center, height);
            }
            center += up * (0.5f * height);
        } else if (def.orientation == 2) {
            side = glm::vec3(1, 0, 0);
            up = glm::vec3(0, 1, 0);
        } else if (drops && view.bodies) {
            glm::vec3 bottom = center;
            float none = 0.0f;
            if (!view.bodies->clip(bottom, none)) return;
            shown *= view.bodies->in_front(bottom, none);
        }
        side *= 0.5f * width;
        up *= 0.5f * height;

        const int cells = atlas_side(def.frames);
        int frame = 0;
        if (cells > 1 && std::isfinite(def.rate * p.age)) {
            frame = static_cast<int>(std::fmod(def.rate * p.age, static_cast<float>(def.frames)));
            if (frame < 0) frame += def.frames;
        }
        const float tile = 1.0f / static_cast<float>(cells);
        const float u = static_cast<float>(frame % cells) * tile;
        const float v = static_cast<float>(frame / cells) * tile;
        auto channel = [&](int shift) {
            const float byte = static_cast<float>((p.colour >> shift) & 255u);
            return static_cast<std::uint8_t>(std::clamp(byte * view.light + 0.5f, 0.0f, 255.0f));
        };
        const auto r = channel(16), g = channel(8), b = channel(0), a = static_cast<std::uint8_t>(static_cast<float>(p.colour >> 24) * shown + 0.5f);
        auto& quads = groups[slots_for_drop[step]].quads;
        auto emit = [&](const glm::vec3& at, float s, float t) {
            quads.push_back({at.x, at.y, at.z, s, t, r, g, b, a});
        };
        emit(center - side - up, u, v + tile);
        emit(center + side - up, u + tile, v + tile);
        emit(center + side + up, u + tile, v);
        emit(center - side + up, u, v);
    }
};

PortableWeather::PortableWeather(Renderer& renderer) : state_(std::make_unique<State>(renderer)) {
    const std::uint32_t white = 0xffffffffu;
    auto& fallback = state_->groups.emplace_back();
    fallback.texture = renderer.texture(1, 1, std::as_bytes(std::span(&white, 1)));
}

PortableWeather::~PortableWeather() = default;

void PortableWeather::load_textures(const GameDir& game, const game::PrecipitationDefinitions& defs) {
    for (const auto& kind : defs.kinds) {
        for (const auto& d : kind.falling) state_->load(game, key(d));
        for (const auto& d : kind.splashing) state_->load(game, key(d));
    }
}

void PortableWeather::append(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj,
                             const glm::vec3& camera, const glm::vec3& forward, float pixel,
                             const game::PrecipitationField& field, float light, const PrecipitationStyle& style,
                             const RainBodies* bodies) {
    auto& s = *state_;
    s.renderer.release(std::exchange(s.vertices, {}));
    const auto* defs = field.definitions().kind(field.kind());
    if (!defs || field.active().empty()) return;
    const auto right = unit_or_x(glm::cross(forward, glm::vec3(0, 0, 1)));
    const View view{camera, forward, right, glm::cross(right, forward), pixel, light, style, bodies};
    for (auto& group : s.groups) group.quads.clear();
    s.slots(defs->falling, s.falling);
    s.slots(defs->splashing, s.splashing);
    for (const auto index : field.active()) {
        const auto& p = field.particles()[index];
        if (p.state == game::PrecipitationParticle::Falling) {
            const auto f = static_cast<std::size_t>(p.falling);
            if (f < s.falling.size()) s.quad(view, p, defs->falling[f], s.falling[f]);
        } else if (p.state == game::PrecipitationParticle::Splashing) {
            const auto f = static_cast<std::size_t>(p.splash);
            if (f < s.splashing.size()) s.quad(view, p, defs->splashing[f], s.splashing[f]);
        }
    }

    s.combined.clear();
    constexpr auto limit = std::size_t{game::PrecipitationField::kParticles} * 4;
    for (auto& group : s.groups) {
        if (group.quads.size() > limit - s.combined.size()) group.quads.resize(limit - s.combined.size());
        s.combined.insert(s.combined.end(), group.quads.begin(), group.quads.end());
    }
    if (s.combined.empty()) return;
    if (!s.indices.id) {
        std::vector<std::uint32_t> indices;
        indices.reserve(game::PrecipitationField::kParticles * 6);
        for (std::uint32_t i = 0; i < limit; i += 4)
            indices.insert(indices.end(), {i, i + 1, i + 2, i, i + 2, i + 3});
        s.indices = s.renderer.indices(indices);
    }
    rhi::Draw draw{};
    s.vertices = s.renderer.frame_vertices(s.combined);
    draw.vertices = s.vertices;
    draw.indices = s.indices;
    draw.blend = rhi::Blend::Alpha;
    std::memcpy(draw.transform, glm::value_ptr(view_proj), sizeof(draw.transform));
    for (const auto& group : s.groups) {
        if (group.quads.empty()) continue;
        draw.texture = group.texture;
        draw.index_count = static_cast<std::uint32_t>(group.quads.size() / 4 * 6);
        draws.push_back(draw);
        draw.first_index += draw.index_count;
    }
}

} // namespace hailstone::render
