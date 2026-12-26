#include "render/portable_fx.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>

#include <glm/gtc/type_ptr.hpp>

#include "render/culling.h"
#include "render/fx_geometry.h"
#include "render/renderer.h"

namespace hailstone::render {
namespace {

constexpr std::array<glm::vec2, 4> corners{{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}};

std::uint8_t channel(float value) {
    return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
}

glm::vec3 direction(const glm::vec3& vector, const glm::vec3& fallback) {
    const float len = glm::length(vector);
    return len > 1e-4f ? vector / len : fallback;
}

// The shared shader takes a texture sample and four interpolated floats. Use
// the floats for precise local coordinates and the seed, and a two-by-two
// bilinear ramp for two additional positive sizes, stored as x/(1+x).
float size_coord(float value) {
    return 0.25f + 0.5f * value / (1.0f + value);
}

void flame(std::vector<rhi::Vertex>& stream, const glm::vec3& camera, const FireSource& f) {
    const glm::vec3 toward = direction({camera.x - f.base.x, camera.y - f.base.y, 0}, {1, 0, 0});
    const glm::vec3 right(-toward.y, toward.x, 0);
    const float half_width = f.width * 0.5f;
    const auto foot = f.base + toward * (half_width * 0.6f);
    const auto tint = f.tint * 0.5f;
    // fire.vert's upright quad, including room for embers above the tip.
    for (const auto& c : corners) {
        const float x = 1.4f * c.x, y = c.y < 0 ? -0.1f : 1.7f;
        const auto p = foot + right * (x * half_width) + glm::vec3(0, 0, y * f.height);
        stream.push_back({p.x, p.y, p.z, size_coord(half_width), size_coord(f.height),
                          channel(tint.r), channel(tint.g), channel(tint.b), channel(f.recolor),
                          x, y, f.seed, f.intensity});
    }
}

void spell(std::vector<rhi::Vertex>& stream, const glm::vec3& camera, const SpellFxPiece& piece) {
    using Kind = SpellFxPiece::Kind;
    const float a = piece.radius_a, b = piece.radius_b;
    const auto kind = piece.kind;
    const auto flags = static_cast<std::uint8_t>(static_cast<unsigned>(kind) + 8u *
        static_cast<unsigned>(std::clamp(piece.phase, 0.0f, 2.0f)));
    float len = 0.0f;
    auto emit = [&](const glm::vec3& p, const glm::vec2& local) {
        stream.push_back({p.x, p.y, p.z, size_coord(b), size_coord(a), flags, piece.element,
                          channel(piece.age), channel(piece.intensity), local.x, local.y, piece.seed, len});
    };
    // spell_fx.vert's orbs face the camera, a comet's ring lies level on the ground.
    if (kind == Kind::Orb || kind == Kind::Burst) {
        const auto forward = direction(piece.a - camera, {0, 1, 0});
        const auto right = direction(glm::cross(forward, glm::vec3(0, 0, 1)), {1, 0, 0});
        const auto up = glm::cross(right, forward);
        for (const auto& c : corners) emit(piece.a + (right * c.x + up * c.y - forward * 0.5f) * a, c);
    } else if (kind == Kind::Ring) {
        for (const auto& c : corners) emit(piece.a + glm::vec3(c.x * a, c.y * a, 0.3f), c);
    } else {
        const auto axis = piece.a - piece.b;
        len = glm::length(axis);
        const auto dir = direction(axis, {0, 0, 1});
        const auto side = direction(glm::cross(dir, (piece.a + piece.b) * 0.5f - camera), {1, 0, 0});
        const float swing = kind == Kind::Beam ? std::min(len * 0.09f, 3.5f) : 0.0f;
        for (const auto& c : corners) {
            const float along = c.x < 0 ? -b : len + a;
            const float across = c.y * ((c.x < 0 ? b : a) + swing);
            emit(piece.b + dir * along + side * across, {along, across});
        }
    }
}

} // namespace

struct PortableFx::State {
    explicit State(Renderer& owner) : renderer(owner) {}
    ~State() {
        for (auto* batch : {&fires, &spells}) {
            renderer.release(batch->vertices);
            renderer.release(batch->indices);
        }
        renderer.release(ramp);
    }

    Renderer& renderer;
    rhi::Texture ramp;
    struct Batch {
        rhi::Buffer vertices, indices;
        std::size_t capacity = 0;
    } fires, spells;
    std::vector<rhi::Vertex> stream;

    void append(std::vector<rhi::Draw>& draws, Batch& batch, const glm::mat4& vp, float surface) {
        renderer.release(std::exchange(batch.vertices, {}));
        if (stream.empty()) return;
        if (!ramp.id) {
            constexpr std::array<std::uint8_t, 16> texels{
                0,   0, 0, 255, 255,   0, 0, 255,
                0, 255, 0, 255, 255, 255, 0, 255,
            };
            ramp = renderer.texture(2, 2, std::as_bytes(std::span(texels)));
        }
        const auto count = stream.size() / 4;
        if (batch.capacity < count) {
            std::size_t capacity = 16;
            while (capacity < count) capacity *= 2;
            std::vector<std::uint32_t> indices;
            indices.reserve(capacity * 6);
            for (std::uint32_t i = 0; i < capacity; ++i)
                for (auto corner : {0u, 1u, 2u, 0u, 2u, 3u}) indices.push_back(i * 4 + corner);
            renderer.release(std::exchange(batch.indices, renderer.indices(indices)));
            batch.capacity = capacity;
        }
        batch.vertices = renderer.frame_vertices(stream);
        auto& draw = draws.emplace_back();
        draw.texture = ramp;
        draw.vertices = batch.vertices;
        draw.indices = batch.indices;
        draw.index_count = static_cast<std::uint32_t>(count * 6);
        draw.blend = rhi::Blend::Additive;
        std::copy_n(glm::value_ptr(vp), 16, draw.transform);
        draw.light[15] = surface;
    }
};

PortableFx::PortableFx(Renderer& renderer) : state_(std::make_unique<State>(renderer)) {}
PortableFx::~PortableFx() = default;

void PortableFx::append_fires(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj, const glm::vec3& camera,
                              std::span<const FireSource> fires, float range, const Mirror* mirror) {
    auto& s = *state_;
    s.stream.clear();
    const auto frustum = frustum_from(view_proj);
    for (const auto& fire : fires) {
        if (s.stream.size() == kMaxFireSources * 4) break;
        if (!(fire.width > 0 && fire.height > 0 && fire.intensity > 0) ||
            !std::isfinite(fire.width + fire.height + fire.intensity + fire.seed)) continue;
        const auto offset = fire.base - camera;
        if (!(glm::dot(offset, offset) <= range * range)) continue;
        const auto center = fire.base + glm::vec3(0, 0, 0.8f * fire.height);
        const glm::vec3 extent(fire.width, fire.width, fire.height);
        const bool seen = box_in_frustum(frustum, {center - extent, center + extent});
        const bool reflected = mirror && fire_reflected(fire, mirror->height) &&
                               fire_in_view(fire, mirror->view_proj, camera, range);
        if (seen || reflected) flame(s.stream, camera, fire);
    }
    s.append(draws, s.fires, view_proj, 11.0f);
}

void PortableFx::append_spells(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj, const glm::vec3& camera,
                               std::span<const SpellFxPiece> pieces) {
    auto& s = *state_;
    s.stream.clear();
    for (const auto& piece : pieces) {
        if (s.stream.size() == kMaxSpellFxPieces * 4) break;
        if (piece.radius_a > 0 && piece.intensity > 0) spell(s.stream, camera, piece);
    }
    s.append(draws, s.spells, view_proj, 12.0f);
}

} // namespace hailstone::render
