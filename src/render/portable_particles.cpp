#include "render/portable_particles.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>

#include <glm/gtc/type_ptr.hpp>

#include "core/game_dir.h"
#include "core/worker_pool.h"
#include "game/particles.h"
#include "render/culling.h"
#include "render/particle_geometry.h"
#include "render/particle_textures.h"
#include "render/portable_particle_frame.h"
#include "render/renderer.h"
#include "render/texture_prepare.h"

namespace hailstone::render {
namespace {

constexpr std::size_t kMaxQuads = kMaxParticleQuads;

// A texture put up, at its ParticleTextures slot.
struct Sprite {
    rhi::Texture texture;
    glm::vec2 inset{};
    bool smoke = false;
};

// Quads per chunk on the workers: a quad is a few dozen operations, so a chunk is worth handing over at this many.
constexpr std::size_t kQuadGrain = 512;

struct Item {
    float dist2;
    const game::Particle* particle;
    const assets::EmitterDefinition* definition;
    const Sprite* sprite;
    bool rows_bottom_up; // ParticleFrameLook's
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

// Writes the item's four corners at `out`; false (and `out` untouched) when it shows nothing.
bool quad(const Item& item, const Camera& camera, bool modern, rhi::Vertex* out) {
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
        const float top = item.rows_bottom_up ? 1.0f : 0.0f;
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
        out[i] = {v.x, v.y, v.z, coord.x, coord.y, r, g, b, a};
    }
    return true;
}

} // namespace

struct PortableParticles::State {
    State(Renderer& owner, const GameDir& folder, TextureReader source) : renderer(owner), names(folder) {
        // For the module's stream an image goes up as the Vulkan renderer's does (TextureUse::Color: its colour mips
        // built, a compressed one kept so); for the draws, level zero as RGBA8.
        names.set_levels(renderer.draws_particles() ? ParticleLevels::All : ParticleLevels::FirstRgba8);
        names.set_reader(std::move(source), true);
    }
    ~State() {
        renderer.release(vertices);
        renderer.release(indices);
        for (const auto& sprite : sprites) renderer.release(sprite.texture);
        if (!table.empty()) renderer.release(table.front());
    }

    Renderer& renderer;
    std::vector<Sprite> sprites; // by slot (slot 0, the white one, has none)
    std::vector<Item> order;
    std::vector<rhi::Vertex> stream;
    std::vector<std::uint8_t> built; // append's: each item's quad made (else four zero corners: nothing drawn)
    rhi::Buffer vertices, indices;
    std::size_t quads = 0;
    // The module's stream (rhi::Particles): the textures by slot, slot 0 white, and the builder.
    std::vector<rhi::Texture> table;
    ParticleStreamBuilder builder;
    // The textures asked for, their slots and the thread loading them (shared with the Vulkan renderer's
    // ParticleRenderer). Last, so its loader stops first: its jobs use the reader and the game folder.
    ParticleTextures names;

    void ensure_white() {
        if (!table.empty()) return;
        constexpr std::uint32_t white = 0xffffffffu;
        table.push_back(renderer.texture(1, 1, std::as_bytes(std::span(&white, 1))));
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

void PortableParticles::wait_idle() { state_->names.wait_idle(); }

void PortableParticles::request_textures(const game::ParticleSystem& particles) { state_->names.request(particles); }

void PortableParticles::upload_textures() {
    auto& s = *state_;
    s.names.install([&](std::uint32_t slot, const std::string& name, LoadedParticleTexture& loaded) {
        auto& image = *loaded.image;
        if (s.sprites.size() <= slot) s.sprites.resize(slot + 1);
        auto& sprite = s.sprites[slot];
        sprite.inset = glm::vec2(0.5f) / glm::vec2(image.width, image.height);
        sprite.smoke = name.find("smoke") != std::string::npos;
        if (s.renderer.draws_particles() && texture_image_complete(image)) {
            sprite.texture = s.renderer.image(std::move(image));
        } else if (image.format == assets::PixelFormat::RGBA8) {
            sprite.texture = s.renderer.texture(image.width, image.height, image.mips.front());
        } else {
            const auto rgba = assets::to_rgba8(image);
            sprite.texture = s.renderer.texture(rgba.width, rgba.height, rgba.mips.front());
        }
        if (s.renderer.draws_particles()) {
            // At its slot in the module's table: they come up in slot order, after the white one.
            s.ensure_white();
            s.table.push_back(sprite.texture);
        }
    });
}

std::optional<glm::vec3> PortableParticles::texture_color(const std::string& name) const {
    return state_->names.color(name);
}

std::span<const rhi::Texture> PortableParticles::texture_table() {
    state_->ensure_white();
    return state_->table;
}

std::uint32_t PortableParticles::build_stream(const ParticleStreamScene& scene, const game::ParticleSystem& particles,
                                              const ParticleStreamBuilder::Room& room,
                                              std::vector<ParticleBatch>& batches) {
    auto& s = *state_;
    // Each definition's look as ParticleRenderer's draw makes it: its frames' slots in the table, skipped where the
    // texture is not up (or is missing, or came past the limit).
    s.names.begin_looks(particles);
    const auto look = [&s](std::size_t definition) -> const ParticleDefinitionLook& { return s.names.look(definition); };
    return s.builder.build(scene, particles, look, room, batches);
}

void PortableParticles::append(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj, const glm::mat4& view,
                               const game::ParticleSystem& particles, bool modern,
                               std::span<const std::uint8_t> hidden, PortableParticleFrame* frame, bool air,
                               const SpellFill& spell_fill, std::span<const NightGlow> glows) {
    auto& s = *state_;
    s.renderer.release(std::exchange(s.vertices, {}));
    if (frame && s.renderer.draws_particles()) {
        // The module draws them as Vulkan does: built with the frame's lighting (PortableParticleFrame::build).
        frame->defer(*this, particles, view_proj, view, draws.size(), hidden, air, spell_fill, glows);
        return;
    }
    s.stream.clear();
    s.order.clear();
    const auto frustum = frustum_from(view_proj);
    const Camera camera(view);
    const auto& emitters = particles.emitters();
    s.names.begin_looks(particles);
    for (std::size_t i = 0; i < emitters.size(); ++i) {
        if (i < hidden.size() && hidden[i]) continue;
        const auto& emitter = emitters[i];
        if (emitter.definition >= particles.definitions().size()) continue;
        const auto& look = s.names.look(emitter.definition);
        const auto& d = particles.definitions()[emitter.definition];
        for (const auto& p : emitter.particles) {
            const auto& shown = look.frames[p.frame % look.frames.size()];
            if (shown.skip || shown.tex >= s.sprites.size() || p.hidden || !(p.color.a > 0.0f)) continue;
            const Sprite* sprite = &s.sprites[shown.tex];
            if (!sprite->texture.id) continue;
            if (!particle_in_view(frustum, p.position, std::max(p.length, p.width), p.height, p.size_factor)) continue;
            const auto delta = p.position - camera.eye;
            const float z = glm::dot(delta, camera.forward);
            if (!modern && (z < 2.0f || z > 500.0f)) continue;
            const float distance2 = glm::dot(delta, delta);
            if (!std::isfinite(distance2)) continue;
            s.order.push_back({distance2, &p, &d, sprite, shown.rows_bottom_up});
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
    // Each item's quad in its own four corners, on the workers as the Vulkan renderer's (ParticleRenderer): one that
    // shows nothing keeps four zero corners, a point, inside whichever draw it falls in.
    s.stream.assign(s.order.size() * 4, rhi::Vertex{});
    s.built.assign(s.order.size(), 0);
    core::parallel_for(s.order.size(), kQuadGrain, [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i)
            s.built[i] = quad(s.order[i], camera, modern, s.stream.data() + i * 4) ? 1 : 0;
    });
    const auto first = draws.size();
    std::uint32_t gap = 0; // quads that show nothing since the last one that does
    for (std::size_t i = 0; i < s.order.size(); ++i) {
        if (!s.built[i]) {
            ++gap;
            continue;
        }
        const auto& item = s.order[i];
        const auto blend = item.definition->additive ? rhi::Blend::Additive : rhi::Blend::Alpha;
        const auto texture = item.sprite->texture;
        if (draws.size() == first || draws.back().texture.id != texture.id || draws.back().blend != blend) {
            auto& draw = draws.emplace_back();
            draw.texture = texture;
            draw.blend = blend;
            draw.first_index = static_cast<std::uint32_t>(i * 6);
            std::copy_n(glm::value_ptr(view_proj), 16, draw.transform);
            if (modern) draw.light[15] = item.definition->additive && !item.sprite->smoke ? 6.0f : 14.0f;
        } else {
            draws.back().index_count += gap * 6; // the points between keep the quads after them in place
        }
        gap = 0;
        draws.back().index_count += 6;
    }
    if (draws.size() == first) {
        s.stream.clear();
        return;
    }
    // The quads after the last draw show nothing.
    const auto& last = draws.back();
    s.stream.resize((last.first_index + last.index_count) / 6 * 4);
    s.ensure_indices(s.stream.size() / 4);
    s.vertices = s.renderer.frame_vertices(s.stream);
    for (std::size_t i = first; i < draws.size(); ++i) {
        draws[i].vertices = s.vertices;
        draws[i].indices = s.indices;
    }
}

} // namespace hailstone::render
