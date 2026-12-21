#include "render/portable_particles.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <utility>

#include <glm/gtc/type_ptr.hpp>

#include "core/game_dir.h"
#include "core/latest_jobs.h"
#include "game/particles.h"
#include "render/culling.h"
#include "render/particle_geometry.h"
#include "render/particle_textures.h"
#include "render/renderer.h"

namespace hailstone::render {
namespace {

constexpr std::size_t kMaxQuads = kMaxParticleQuads;

struct Sprite {
    rhi::Texture texture;
    glm::vec3 color{};
    glm::vec2 inset{};
    bool bmp = false;
    bool smoke = false;
};

struct Item {
    float dist2;
    const game::Particle* particle;
    const assets::EmitterDefinition* definition;
    const Sprite* sprite;
};

struct Camera {
    glm::vec3 right, up, eye, forward;
    explicit Camera(const glm::mat4& view)
        : right(view[0][0], view[1][0], view[2][0]), up(view[0][1], view[1][1], view[2][1]),
          eye(-glm::transpose(glm::mat3(view)) * glm::vec3(view[3])), forward(glm::cross(up, right)) {}
};

std::uint8_t channel(float x) {
    if (!(x > 0.0f)) return 0;
    return static_cast<std::uint8_t>(std::lround(std::min(1.0f, x) * 255.0f));
}

bool quad(const Item& item, const Camera& camera, bool modern, std::vector<rhi::Vertex>& vertices) {
    const auto& p = *item.particle;
    const auto& d = *item.definition;
    const auto& sprite = *item.sprite;
    std::array<glm::vec3, 4> corners;
    std::array<glm::vec2, 4> uv;
    const float z = glm::dot(p.position - camera.eye, camera.forward);
    if (d.billboard == game::kTriangleBillboard) {
        // The second triangle collapses to a point, sharing the ordinary quad index buffer.
        for (std::size_t i = 0; i < 3; ++i) {
            corners[i] = p.position + p.axes[static_cast<glm::length_t>(i)];
            uv[i] = p.uvs[i];
        }
        corners[3] = corners[0];
        uv[3] = uv[0];
    } else {
        if (!particle_corners(p, d.billboard, camera.right, camera.up, corners)) return false;
        if (d.depth_offset != 0.0f && z > 0.0f) {
            const float scale = (z - d.depth_offset) / z;
            if (!(scale > 0.0f)) return false;
            for (auto& corner : corners) corner = camera.eye + (corner - camera.eye) * scale;
        }
        const auto frame = particle_texture_frame(d, p.frame);
        const glm::vec2 cell(frame.atlas_frame % frame.grid.x, frame.atlas_frame / frame.grid.x);
        const float top = particle_rows_bottom_up(d, sprite.bmp) ? 1.0f : 0.0f;
        if (d.billboard == game::kTailBillboard)
            uv = {{{1, 0}, {1, 1}, {0, 1}, {0, 0}}};
        else
            uv = {{{0, top}, {1, top}, {1, 1 - top}, {0, 1 - top}}};
        for (auto& coord : uv) coord = (cell + coord) / glm::vec2(frame.grid);
    }
    float alpha = p.color.a;
    if (modern) {
        const float size = std::max(p.width, p.height) * p.size_factor;
        alpha *= std::clamp((z - 1.0f) / std::max(1.0f, size * 0.25f), 0.0f, 1.0f);
    }
    const auto a = channel(alpha);
    if (!a) return false;
    const auto r = channel(p.color.r), g = channel(p.color.g), b = channel(p.color.b);
    for (std::size_t i = 0; i < 4; ++i) {
        const auto& v = corners[i];
        auto coord = uv[i];
        // The shared sampler repeats. Keep clamp-only sprites within the edge texels.
        if (!(d.wrap & 1u)) coord.x = std::clamp(coord.x, sprite.inset.x, 1.0f - sprite.inset.x);
        if (!(d.wrap & 2u)) coord.y = std::clamp(coord.y, sprite.inset.y, 1.0f - sprite.inset.y);
        vertices.push_back({v.x, v.y, v.z, coord.x, coord.y, r, g, b, a});
    }
    return true;
}

} // namespace

struct PortableParticles::State {
    State(Renderer& owner, const GameDir& folder, TextureReader source)
        : renderer(owner), game(folder), reader(std::move(source)) {}
    ~State() {
        loader.reset(); // Join before releasing the archive reader and the folder it uses.
        renderer.release(vertices);
        renderer.release(indices);
        for (const auto& entry : sprites) renderer.release(entry.second.texture);
    }

    Renderer& renderer;
    const GameDir& game;
    TextureReader reader;
    std::unique_ptr<core::LatestJobs<std::string, LoadedParticleTexture>> loader;
    std::unordered_map<std::string, Sprite> sprites;
    std::string key;
    struct Look {
        std::vector<const Sprite*> frames;
        std::uint32_t pass = 0;
    };
    std::vector<Look> looks;
    std::uint32_t pass = 0;
    std::vector<Item> order;
    std::vector<rhi::Vertex> stream;
    rhi::Buffer vertices, indices;
    std::size_t quads = 0;

    const std::string& lower(const std::string& name) {
        key.assign(name);
        for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return key;
    }

    const Sprite* request(const std::string& texture) {
        if (texture.empty()) return nullptr;
        const auto& name = lower(texture);
        if (auto it = sprites.find(name); it != sprites.end()) return &it->second;
        if (sprites.size() >= kMaxParticleTextures) return nullptr;
        auto& sprite = sprites[name];
        sprite.smoke = name.find("smoke") != std::string::npos;
        if (!loader) loader = std::make_unique<core::LatestJobs<std::string, LoadedParticleTexture>>();
        loader->submit(name, [name, folder = &game, source = reader] {
            auto loaded = load_particle_texture(name, source ? source(name) : std::nullopt, *folder);
            if (loaded.image && loaded.image->format != assets::PixelFormat::RGBA8)
                *loaded.image = assets::to_rgba8(*loaded.image);
            return loaded;
        });
        return &sprite;
    }

    void ensure_indices(std::size_t count) {
        if (count <= quads) return;
        const auto capacity = std::min(kMaxQuads, std::max(count, quads * 2));
        std::vector<std::uint32_t> list;
        list.reserve(6 * capacity);
        for (std::uint32_t i = 0; i < capacity; ++i)
            for (auto corner : {0u, 1u, 2u, 0u, 2u, 3u}) list.push_back(i * 4 + corner);
        renderer.release(std::exchange(indices, renderer.indices(list)));
        quads = capacity;
    }
};

PortableParticles::PortableParticles(Renderer& renderer, const GameDir& game, TextureReader reader)
    : state_(std::make_unique<State>(renderer, game, std::move(reader))) {}
PortableParticles::~PortableParticles() = default;

void PortableParticles::wait_idle() {
    if (state_->loader) state_->loader->wait_idle();
}

void PortableParticles::request_textures(const game::ParticleSystem& particles) {
    auto& s = *state_;
    if (++s.pass == 0) {
        s.looks.clear();
        ++s.pass;
    }
    s.looks.resize(particles.definitions().size());
    for (const auto& emitter : particles.emitters()) {
        if (emitter.definition >= s.looks.size()) continue;
        auto& look = s.looks[emitter.definition];
        if (look.pass == s.pass) continue;
        look.pass = s.pass;
        look.frames.clear();
        const auto& d = particles.definitions()[emitter.definition];
        if (d.texture_frames.empty()) look.frames.push_back(s.request(d.texture));
        else for (const auto& name : d.texture_frames) look.frames.push_back(s.request(name));
    }
}

void PortableParticles::upload_textures() {
    auto& s = *state_;
    if (!s.loader) return;
    for (auto& [name, loaded] : s.loader->take()) {
        if (!loaded.image || loaded.image->mips.empty()) continue;
        const auto& image = *loaded.image;
        auto& sprite = s.sprites.at(name);
        sprite.texture = s.renderer.texture(image.width, image.height, image.mips.front());
        sprite.color = loaded.color;
        sprite.bmp = loaded.bmp;
        sprite.inset = glm::vec2(0.5f) / glm::vec2(image.width, image.height);
    }
}

std::optional<glm::vec3> PortableParticles::texture_color(const std::string& name) const {
    auto& s = *state_;
    auto it = s.sprites.find(s.lower(name));
    if (it == s.sprites.end() || !it->second.texture.id) return std::nullopt;
    return it->second.color;
}

void PortableParticles::append(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj, const glm::mat4& view,
                               const game::ParticleSystem& particles, bool modern,
                               std::span<const std::uint8_t> hidden) {
    auto& s = *state_;
    s.renderer.release(std::exchange(s.vertices, {}));
    s.stream.clear();
    s.order.clear();
    const auto frustum = frustum_from(view_proj);
    const Camera camera(view);
    const auto& emitters = particles.emitters();
    for (std::size_t i = 0; i < emitters.size(); ++i) {
        if (i < hidden.size() && hidden[i]) continue;
        const auto& emitter = emitters[i];
        if (emitter.definition >= s.looks.size() || emitter.definition >= particles.definitions().size()) continue;
        const auto& look = s.looks[emitter.definition];
        if (look.frames.empty() || look.pass != s.pass) continue;
        const auto& d = particles.definitions()[emitter.definition];
        for (const auto& p : emitter.particles) {
            const auto* sprite = look.frames[p.frame % look.frames.size()];
            if (!sprite || !sprite->texture.id || p.hidden || !(p.color.a > 0.0f)) continue;
            if (!particle_in_view(frustum, p.position, std::max(p.length, p.width), p.height, p.size_factor)) continue;
            const auto delta = p.position - camera.eye;
            const float z = glm::dot(delta, camera.forward);
            if (!modern && (z < 2.0f || z > 500.0f)) continue;
            const float distance2 = glm::dot(delta, delta);
            if (!std::isfinite(distance2)) continue;
            s.order.push_back({distance2, &p, &d, sprite});
            if (!modern && s.order.size() == kMaxQuads) break;
            // Bound transient memory even if many emitters fill their rings together.
            if (s.order.size() == 2 * kMaxQuads) {
                std::nth_element(s.order.begin(), s.order.begin() + kMaxQuads, s.order.end(),
                                 [](const Item& a, const Item& b) { return a.dist2 < b.dist2; });
                s.order.resize(kMaxQuads);
            }
        }
        if (!modern && s.order.size() == kMaxQuads) break;
    }
    if (modern) keep_nearest_back_to_front(s.order, kMaxQuads);
    const auto first = draws.size();
    for (const auto& item : s.order) {
        if (!quad(item, camera, modern, s.stream)) continue;
        const auto blend = item.definition->additive ? rhi::Blend::Additive : rhi::Blend::Alpha;
        const auto texture = item.sprite->texture;
        if (draws.size() == first || draws.back().texture.id != texture.id || draws.back().blend != blend) {
            auto& draw = draws.emplace_back();
            draw.texture = texture;
            draw.blend = blend;
            draw.first_index = static_cast<std::uint32_t>((s.stream.size() / 4 - 1) * 6);
            std::copy_n(glm::value_ptr(view_proj), 16, draw.transform);
            if (modern) draw.light[15] = item.definition->additive && !item.sprite->smoke ? 6.0f : 14.0f;
        }
        draws.back().index_count += 6;
    }
    if (s.stream.empty()) return;
    s.ensure_indices(s.stream.size() / 4);
    s.vertices = s.renderer.vertices(s.stream);
    for (std::size_t i = first; i < draws.size(); ++i) {
        draws[i].vertices = s.vertices;
        draws[i].indices = s.indices;
    }
}

} // namespace hailstone::render
