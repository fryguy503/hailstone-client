#pragma once

// The particles' stream as the Vulkan renderer draws it (render/particle_renderer.h), without the GPU: the modern
// lighting's one stream sorted back to front, each particle lit and hazed here, and the classic lighting's quads by
// emitter; built on the workers. ParticleRenderer draws it from its own vertex buffer, the Direct3D 12 module
// (rhi::Particles) from the host's copy, both with particle.vert and particle.frag.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "render/night_life.h"
#include "render/particle_geometry.h"
#include "render/rhi.h"
#include "render/spell_fill.h"

namespace hailstone::game { class ParticleSystem; }

namespace hailstone::render {

struct SceneLighting;
struct ParticleLampGrid;

// The modern light on a puff of smoke or dust (or a plant, render/flora_renderer.h) at a point, as the objects'
// shading (shaders/object.frag) without a normal: the sky and the ground ambient mixed as for a surface facing a
// little up, 0.3 of the sun's or moon's light, the special ambient and half of each point light's pool round it; at
// least the light floor. The frame's part (the ambient and the lights' linear colours) is worked out once, so many
// particles or plants under one SceneLighting get the same light. shaders/lighting.glsl apply_haze there too: what
// shows through, the colour in front, and under water what the water absorbs on the way.
class ParticleLight {
public:
    explicit ParticleLight(const SceneLighting& l, const ParticleLampGrid* grid = nullptr);
    glm::vec3 at(const glm::vec3& p) const;

private:
    struct Light {
        glm::vec3 position{0.0f};
        float radius = 0.0f;
        glm::vec3 color{0.0f}; // linear
    };
    glm::vec3 base_{0.0f};
    float floor_ = 0.0f;
    glm::vec3 camera_{0.0f};
    float range_ = 0.0f, stacking_ = 1.0f;
    const ParticleLampGrid* grid_ = nullptr;
    std::size_t carried_ = 0;
    std::vector<Light> lights_;
};
struct ParticleHaze {
    glm::vec3 color{0.0f};
    float through = 1.0f;
    glm::vec3 absorb{1.0f};
};
ParticleHaze haze_at(const SceneLighting& l, const glm::vec3& p);

// The modern lighting's scale for additive (glowing) particles: spells and fires light up past white and bloom.
constexpr float kParticleGlow = 2.5f;

// particle.vert's vertex: six for each particle's quad (two triangles, no index buffer).
struct ParticleVertex {
    glm::vec3 position;
    glm::vec2 uv;
    glm::vec4 color;
    std::uint32_t texture; // the texture's slot, and the bits below
    glm::vec4 shade;       // rgb the light it is drawn in (linear), w how deep it fades into the scene (modern)
    glm::vec4 haze;        // rgb the haze's colour in front of it (linear), w how much of it shows through
};
static_assert(sizeof(ParticleVertex) == 72);
// ParticleVertex::texture's bits: additive (modern, and a preview's), the air's motes (a soft round dot), and an
// extension's mesh layer whose texture repeats (EmitterDefinition::wrap) across and up and down. The rest is the slot.
inline constexpr std::uint32_t kParticleAdditiveBit = 0x80000000u;
inline constexpr std::uint32_t kParticleWrapUBit = 0x40000000u, kParticleWrapVBit = 0x20000000u;
inline constexpr std::uint32_t kParticleMoteBit = 0x10000000u;
inline constexpr std::uint32_t kParticleSlotMask = 0x0fffffffu;

// particle.vert / particle.frag's push block.
struct ParticlePush {
    glm::mat4 view_proj{1.0f};
    glm::vec4 screen{0.0f}; // SceneLighting::screen: the depth terms, 1 / the target's size (modern)
    glm::vec4 params{0.0f}; // x: 1 modern, y: preview, z: world effects, w: particle.frag's mark cover (0 none)
};
static_assert(sizeof(ParticlePush) == 96);

// A run of the stream drawn with one pipeline: -1 the modern stream (premultiplied, additive and blended in one
// order), 0 the classic blended, 1 the classic additive.
struct ParticleBatch {
    std::uint32_t first = 0, count = 0; // vertices
    int pipeline = -1;
};

// A definition's texture slots and flipbook grid, by frame (EmitterDefinition::texture_frames): `skip` when its
// texture is not up yet, missing, unnamed or past the limit, so its particles are not drawn rather than drawn white
// (particle_texture_slot).
struct ParticleFrameLook {
    std::uint32_t tex = 0;
    bool skip = false, rows_bottom_up = false;
};
struct ParticleDefinitionLook {
    std::vector<ParticleFrameLook> frames;
    glm::uvec2 grid{1};
    bool known = false, separate_frames = false;
};

struct ParticleStreamScene {
    glm::mat4 view_proj{1.0f}, view{1.0f};
    float glow = 1.0f; // the additive particles' light (kParticleGlow in the modern lighting)
    // The emitters whose entry (by emitter index, when given) is non-zero are left out.
    std::span<const std::uint8_t> hidden;
    // The frame's modern SceneLighting (its haze and screen set): the modern stream; null: the classic quads.
    const SceneLighting* modern = nullptr;
    bool motes = false; // the air's motes round the camera (the zone's layer, modern)
    // The fireflies and wisps (render/night_life.h), after the particles; the modern stream alone.
    std::span<const NightGlow> glows;
    bool scene = true;  // false: a preview (its own clip range; the additive bit in the classic quads too)
    const ParticleLampGrid* lamps = nullptr; // the zone's lamps (ParticleLight), when it has them
    // Added to every vertex's slot: where the owner's textures begin in the table the stream is drawn with.
    std::uint32_t texture_base = 0;
    SpellFill spell_fill;
};

class ParticleStreamBuilder {
public:
    static constexpr std::uint32_t kMaxVertices = 6 * kMaxParticleQuads;
    // A definition's look, asked for on the calling thread at most once a definition a build.
    using Look = std::function<const ParticleDefinitionLook&(std::size_t definition)>;
    // Room for the stream, asked for on the calling thread or on the one that calls build (never a worker).
    using Room = std::function<ParticleVertex*(std::uint32_t vertices)>;

    // Asks once for room, with the most vertices this build can write (at most kMaxVertices), before it writes any;
    // null leaves the stream empty. Writes the stream there and its runs into `batches` (cleared first); returns the
    // vertices written. A quad that shows nothing after its place was given out is six vertices at one point.
    std::uint32_t build(const ParticleStreamScene& s, const game::ParticleSystem& particles, const Look& look_up,
                        const Room& room, std::vector<ParticleBatch>& batches);
    // The pointer overload, for a caller with room for kMaxVertices and for the tests.
    std::uint32_t build(const ParticleStreamScene& s, const game::ParticleSystem& particles, const Look& look_up,
                        ParticleVertex* out, std::vector<ParticleBatch>& batches) {
        return build(s, particles, look_up, [out](std::uint32_t) { return out; }, batches);
    }

private:
    struct OrderItem {
        float dist2;
        std::uint32_t emitter, particle;
    };
    static constexpr std::size_t kQuadGrain = 256;  // modern particles a worker builds at a time
    static constexpr std::size_t kEmitterGrain = 8; // emitters a worker takes at a time
    // build's lists, kept so their memory is reused frame to frame: the modern stream's particles in order; per
    // emitter the particles it shows and the first one's place (the classic quads' first vertex, the modern items in
    // order_); each definition's look and whether its particles are lit (-1 not known yet).
    std::vector<OrderItem> order_;
    std::vector<std::uint32_t> emitter_quads_, emitter_firsts_;
    std::vector<const ParticleDefinitionLook*> looks_;
    std::vector<std::int8_t> lit_by_definition_;
    SpellFillBudget spell_budget_;
    std::vector<float> emitter_fill_;
};

// Whether any particle shows in the modern stream (ParticleStreamBuilder::build's own test); `hidden` as
// ParticleStreamScene's.
bool particles_in_view(const game::ParticleSystem& particles, const glm::mat4& view_proj,
                       std::span<const std::uint8_t> hidden = {});

inline constexpr std::uint32_t kFirstParticleVertices = rhi::Particles::kFirstVertices;
// What a buffer of `capacity` vertices grows to for `needed`: itself when it is enough, else doubled from
// kFirstParticleVertices on, at most ParticleStreamBuilder::kMaxVertices.
std::uint32_t grown_particle_vertices(std::uint32_t capacity, std::uint32_t needed);

} // namespace hailstone::render
