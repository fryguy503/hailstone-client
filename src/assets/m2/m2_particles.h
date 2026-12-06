#pragma once

// M2 particle emitters run over time (docs/formats/m2.md "Particles"): each frame an emitter takes its tracks' values
// in the playing sequence, emits, and moves and ages its particles; then each live particle's look (place, size,
// colour, texture cell, spin) is found from its life tracks. As the reference client's CParticleEmitter2 and its plane
// and sphere emitters do (functions and addresses in the code's comments), with its own random numbers: the same
// emitter scatters its particles differently here.
//
// An emitter that names a model (M2ParticleEmitter::geometry_model) draws each particle as that model, turned and
// tumbling (model_look), as the client's CParticle2_Model is.
//
// Not done yet: spline emitters (type 3) emit nothing; child emitters, ground projection, the burst offset, follow
// scaling and fewer particles with distance are left out.
//
// Ribbons run too (M2RibbonRun): a strip of edges left behind a moving point, as the client's CRibbonEmitter does.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "assets/m2/m2.h"

namespace hailstone::assets {

struct M2Particle {
    glm::vec3 position{0.0f}; // in the world, or in the emitter's frame (M2ParticleFlags::kInEmitterFrame)
    glm::vec3 velocity{0.0f};
    float age = 0.0f;       // s
    float life_seed = 0.0f; // -1..1: its life is the life track's plus this times the life variation
    std::uint32_t seed = 0; // its size, spin and texture cell variations
    // A particle drawn as a model: its turn (in the world, or the emitter's frame as its position is), and its
    // tumble, radians a second about its own axes.
    glm::quat orientation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 tumble{0.0f};
};

// How a particle looks now. Position and velocity in the world.
struct M2ParticleLook {
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
    glm::vec2 half_size{0.0f};
    glm::vec4 color{1.0f}; // 0..1
    std::uint32_t head_cell = 0, tail_cell = 0; // into the texture's rows x cols, row by row
    float spin = 0.0f;                          // radians, turning the quad on the screen
    float tail_length = 0.0f;                   // s of its velocity the tail reaches back
};

// How a particle drawn as a model looks now (CParticleEmitter2::RenderParticle @0x0097A670).
struct M2ParticleModelLook {
    glm::mat4 transform{1.0f}; // the model's place, turn and size in the world
    glm::vec4 color{1.0f};     // its batches' colours times this tint (0..1), their alpha times its alpha
};

// The matrix of emitter `e` of `model`: its bone's (from m2_pose) times its place, turned a quarter about z, as the
// client places an emitter (CM2Model::AnimateParticleST @0x008309C0). Model space; times the model's place in the
// world for the world.
glm::mat4 m2_emitter_matrix(const M2ParticleEmitter& e, const std::vector<glm::mat4>& bones);

class M2EmitterRun {
public:
    // Particles one emitter keeps live at most: more are not emitted until some die.
    static constexpr std::size_t kMaxParticles = 2048;

    // Emitter `index` of `model`, which must outlive the run; `seed` starts its random numbers.
    M2EmitterRun(const M2Model& model, std::size_t index, std::uint32_t seed = 1);

    // Advances `dt` s: the emitter's tracks at `time` ms into sequence `sequence` (global sequences at
    // `global_time`), blended from `from` when given (its visibility not: M2AnimateTrack<uint8_t> takes the new
    // sequence's), `emitter_to_world` its matrix in the world now (m2_emitter_matrix times the model's place).
    void update(float dt, std::size_t sequence, std::uint32_t time, std::uint32_t global_time,
                const glm::mat4& emitter_to_world, const SequenceBlend* from = nullptr);

    // Off: it emits nothing more (its particles live on), as when the effect it belongs to ends. On by default.
    void set_emitting(bool on) { emitting_ = on; }

    std::span<const M2Particle> particles() const { return particles_; }
    // How `p` looks now; nullopt while it twinkles off.
    std::optional<M2ParticleLook> look(const M2Particle& p) const;
    // How `p` looks drawn as the emitter's model; nullopt while it twinkles off.
    std::optional<M2ParticleModelLook> model_look(const M2Particle& p) const;
    const M2ParticleEmitter& emitter() const { return *emitter_; }

private:
    float random_unit();   // 0..1
    float random_signed(); // -1..1
    float life_of(const M2Particle& p) const;
    // Its twinkle now: nullopt while it is off, else its size's factor.
    std::optional<float> twinkle_of(const M2Particle& p) const;
    void emit(float dt, const glm::mat4& to_world, const glm::vec3& from);
    // The particle's velocity and place at birth, in the emitter's frame (CPlaneParticleEmitter::CreateParticle
    // @0x009815C0, CSphereParticleEmitter::CreateParticle @0x00981950, CParticleEmitter2::CreateParticle
    // @0x00979870).
    void create(M2Particle& p, float dt);

    const M2Model* model_;
    const M2ParticleEmitter* emitter_;
    std::uint32_t random_;
    std::vector<M2Particle> particles_;
    // This frame's values of the emitter's tracks (starting from their first values).
    float speed_ = 0.0f, variation_ = 0.0f, latitude_ = 0.0f, longitude_ = 0.0f, gravity_ = 0.0f, life_ = 0.0f;
    float rate_ = 0.0f, width_ = 0.0f, length_ = 0.0f, zsource_ = 0.0f;
    bool visible_ = true;
    bool emitting_ = true;
    float accumulated_ = 0.0f; // particles owed, a fraction of one carried to the next frame
    bool burst_fired_ = false;
    glm::mat4 to_world_{1.0f};
    glm::vec3 last_origin_{0.0f}, velocity_{0.0f}; // the emitter's place last frame and its velocity
    bool placed_ = false;
};

// One edge across a ribbon, in the world: from `below` to `above`.
struct M2RibbonEdge {
    glm::vec3 below{0.0f}, above{0.0f};
    glm::vec4 color{1.0f}; // 0..1, as it was when the edge was left
    float age = 0.0f;      // s
};

// The matrix of ribbon `r` of `model`: its bone's (from m2_pose) moved to its place, as CM2Model::AnimateMT places a
// ribbon. Model space; times the model's place in the world for the world.
glm::mat4 m2_ribbon_matrix(const M2Ribbon& r, const std::vector<glm::mat4>& bones);

// A ribbon emitter run over time, as the reference client's CRibbonEmitter (Update @0x00980090) and
// CM2Model::AnimateMT's ribbon pass do. Each frame it takes its tracks' values, then leaves edges across its path, so
// many a second, each from `height_below` under its point to `height_above` over it along the point's y axis; the edges
// left this frame lie on a curve from the point's place last frame to this one's, along its z axis. Edges age, fall
// with its gravity and are dropped past its edge lifetime. The newest edge is always at the point: the strip runs from
// the oldest edge on to it.
class M2RibbonRun {
public:
    // Ribbon `index` of `model`, which must outlive the run.
    M2RibbonRun(const M2Model& model, std::size_t index);

    // Advances `dt` s: the ribbon's tracks at `time` ms into sequence `sequence` (global sequences at `global_time`),
    // blended from `from` when given (its visibility and texture slot not), `ribbon_to_world` its point's matrix in
    // the world now (m2_ribbon_matrix times the model's place).
    void update(float dt, std::size_t sequence, std::uint32_t time, std::uint32_t global_time,
                const glm::mat4& ribbon_to_world, const SequenceBlend* from = nullptr);

    // Off: it leaves no more edges (those left age on), as when the effect it belongs to ends. On by default.
    void set_emitting(bool on);

    // The edges, oldest first, then the newest at the point; empty when it has none left (the client draws nothing
    // then, CRibbonEmitter::IsDead).
    std::vector<M2RibbonEdge> strip() const;
    // An edge's texture coordinates: u from `u0` at the point on by `u_span` over its edge lifetime (its texture
    // cell's width), v from `v0` at its below side to `v0` + `v_span` at its above side: the texture cell its slot
    // track names, of the texture's rows and columns.
    float u0() const { return cell_u0_; }
    float u_span() const { return cell_u_; }
    float v0() const { return cell_v0_; }
    float v_span() const { return cell_v_; }
    float edge_lifetime() const { return lifetime_; }
    const M2Ribbon& ribbon() const { return *ribbon_; }

private:
    struct Frame {
        glm::vec3 position{0.0f}, up{0.0f}, along{0.0f};
    };
    // The edge at `t` (0: last frame's place, 1: this one's) on the curve between them.
    M2RibbonEdge edge_at(float t) const;
    void set_slot(std::uint32_t slot);

    const M2Model* model_;
    const M2Ribbon* ribbon_;
    float per_second_ = 0.0f, lifetime_ = 0.25f;
    std::size_t capacity_ = 2; // edges kept at most, the newest included
    std::deque<M2RibbonEdge> edges_; // oldest first; the newest, at the point, is head_
    M2RibbonEdge head_;
    // The tracks' values, kept while a track has no keys (the client sets only what is animated).
    glm::vec3 color_{1.0f};
    float alpha_ = 1.0f, above_ = 10.0f, below_ = 10.0f, visibility_ = 1.0f;
    std::uint32_t slot_ = 0;
    float cell_u0_ = 0.0f, cell_v0_ = 0.0f, cell_u_ = 1.0f, cell_v_ = 1.0f;
    float fraction_ = 0.0f; // edges owed, a fraction of one carried to the next frame
    bool placed_ = false;   // the point has a place of last frame
    bool started_ = false;  // past its first update
    bool emitting_ = true;
    Frame last_, now_;
};

} // namespace hailstone::assets
