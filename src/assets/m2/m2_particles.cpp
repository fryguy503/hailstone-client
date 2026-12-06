#include "assets/m2/m2_particles.h"

#include <algorithm>
#include <cmath>

#include <glm/gtc/matrix_transform.hpp>

// How an emitter and a ribbon run: checked against a reconstruction of the reference client (docs/formats/m2.md
// "Particles", THIRD_PARTY.md), as reference only. Knowledge only; none of its code is copied.

namespace hailstone::assets {

namespace {

using namespace M2ParticleFlags;

// A small, fast generator (xorshift32): only the scatter of the particles depends on it.
std::uint32_t next(std::uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

// The n-th number of the series a particle's seed starts: its fixed variations (size, spin, cell) are the same each
// time it is looked at, as the client's CRndSeed of the particle's seed gives.
std::uint32_t seeded(std::uint32_t seed, std::uint32_t n) {
    std::uint32_t s = seed * 0x9e3779b9u + n * 0x85ebca6bu + 0x27d4eb2fu;
    if (s == 0) s = 1;
    next(s);
    return next(s);
}
float seeded_unit(std::uint32_t seed, std::uint32_t n) {
    return static_cast<float>(seeded(seed, n) >> 8) / static_cast<float>(1u << 24);
}
float seeded_signed(std::uint32_t seed, std::uint32_t n) { return seeded_unit(seed, n) * 2.0f - 1.0f; }

} // namespace

glm::mat4 m2_emitter_matrix(const M2ParticleEmitter& e, const std::vector<glm::mat4>& bones) {
    const glm::mat4 bone = e.bone < bones.size() ? bones[e.bone] : glm::mat4(1.0f);
    // The client's fixed turn (rows (0, 1, 0) and (-1, 0, 0) on the left): the emitter's x is the bone's y, its y the
    // bone's -x.
    const glm::mat4 quarter = glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(0, 0, 1));
    return bone * glm::translate(glm::mat4(1.0f), e.position) * quarter;
}

M2EmitterRun::M2EmitterRun(const M2Model& model, std::size_t index, std::uint32_t seed)
    : model_(&model), emitter_(&model.particle_emitters.at(index)), random_(seed ? seed : 1) {
    // The emitter starts from each track's first value (CM2Model's emitter setup).
    const M2ParticleEmitter& e = *emitter_;
    auto first = [](const M2Track<float>& t) {
        const float v = m2_first_value(t, 0.0f);
        return std::isfinite(v) ? v : 0.0f;
    };
    speed_ = first(e.speed);
    variation_ = first(e.variation);
    latitude_ = first(e.latitude);
    longitude_ = first(e.longitude);
    gravity_ = first(e.gravity);
    life_ = first(e.life);
    rate_ = first(e.emission_rate);
    width_ = first(e.width);
    length_ = first(e.length);
    zsource_ = first(e.zsource);
}

float M2EmitterRun::random_unit() { return static_cast<float>(next(random_) >> 8) / static_cast<float>(1u << 24); }
float M2EmitterRun::random_signed() { return random_unit() * 2.0f - 1.0f; }

float M2EmitterRun::life_of(const M2Particle& p) const {
    // At least a millisecond (CParticleEmitter2::StepUpdate @0x0097DD20).
    return std::max(0.001f, life_ + p.life_seed * emitter_->life_variation);
}

void M2EmitterRun::create(M2Particle& p, float dt) {
    const M2ParticleEmitter& e = *emitter_;
    p.age = random_unit() * dt; // born somewhere in the frame
    p.seed = next(random_);
    // The plane and sphere emitters leave the life seed as the reused slot had it; here every particle gets its own.
    p.life_seed = random_signed();
    const float speed = (random_signed() * variation_ + 1.0f) * speed_; // CalcVelocity @0x009792D0
    glm::vec3 position(0.0f), velocity(0.0f);
    if (e.emitter_type == 1) {
        position = {random_signed() * width_ * 0.5f, random_signed() * length_ * 0.5f, 0.0f};
        if (zsource_ == 0.0f) {
            // latitude from straight up, longitude about it
            const float lat = random_signed() * latitude_, lon = random_signed() * longitude_;
            velocity = glm::vec3(std::cos(lon) * std::sin(lat), std::sin(lat) * std::sin(lon), std::cos(lat)) * speed;
        } else {
            const glm::vec3 d = position - glm::vec3(0.0f, 0.0f, zsource_);
            const float len = glm::length(d);
            velocity = len > 0.0f ? d * (speed / len) : glm::vec3(0.0f, 0.0f, speed);
        }
    } else if (e.emitter_type == 2) {
        // A shell from width (the inner radius) to length (the outer); latitude up from the xy plane
        const float radius = random_unit() * (length_ - width_) + width_;
        const float lat = random_signed() * latitude_, lon = random_signed() * longitude_;
        const glm::vec3 dir(std::cos(lon) * std::cos(lat), std::cos(lat) * std::sin(lon), std::sin(lat));
        position = dir * radius;
        if (zsource_ != 0.0f) {
            const glm::vec3 d = position - glm::vec3(0.0f, 0.0f, zsource_);
            const float len2 = glm::dot(d, d);
            velocity = len2 > 0.00000023841858f ? d / std::sqrt(len2) : d;
        } else if (e.flags & kStraightUp) {
            velocity = {0.0f, 0.0f, 1.0f};
        } else {
            velocity = dir;
        }
        velocity *= speed;
    } else {
        // From a point, any way
        const float z = random_signed(), a = random_unit() * 6.2831853f, r = std::sqrt(std::max(0.0f, 1.0f - z * z));
        velocity = glm::vec3(r * std::cos(a), r * std::sin(a), z) * speed;
    }
    if (!(e.flags & kInEmitterFrame)) {
        position = glm::vec3(to_world_ * glm::vec4(position, 1.0f));
        if (e.emitter_type == 1 || e.emitter_type == 2) velocity = glm::mat3(to_world_) * velocity;
    }
    if (e.flags & kInheritVelocity) {
        const float scale = (e.emitter_type == 1 || e.emitter_type == 2) ? random_signed() * variation_ + 1.0f : 1.0f;
        velocity += velocity_ * scale;
    }
    p.position = position;
    p.velocity = velocity;
    if (e.geometry_model.empty()) return;
    // Drawn as a model (CParticleEmitter2::CreateParticle @0x009799C0): turned as the emitter is when it moves in the
    // world (in the emitter's frame, as that frame), tumbling at a random rate. The rate's y and z are as the
    // reconstruction reads them, without the tumble's least value (docs/unknowns.md); kTumbleSign gives each axis a
    // random sign.
    if (!(e.flags & kInEmitterFrame)) {
        glm::mat3 turn(to_world_);
        for (int i = 0; i < 3; ++i) {
            const float len = glm::length(turn[i]);
            if (len > 0.00000023841858f) turn[i] /= len;
        }
        p.orientation = glm::normalize(glm::quat_cast(turn));
    }
    const glm::vec3 span = e.tumble_max - e.tumble_min;
    const float tz = random_unit(), ty = random_unit();
    p.tumble = {random_unit() * span.x + e.tumble_min.x, (ty + 1.0f) * span.y, (tz + 1.0f) * span.z};
    if (e.flags & kTumbleSign)
        for (int i = 0; i < 3; ++i)
            if (next(random_) & 1) p.tumble[i] = -p.tumble[i];
    if (!std::isfinite(p.tumble.x) || !std::isfinite(p.tumble.y) || !std::isfinite(p.tumble.z)) p.tumble = {};
}

void M2EmitterRun::emit(float dt, const glm::mat4& to_world, const glm::vec3& from) {
    const M2ParticleEmitter& e = *emitter_;
    if (e.emitter_type == 3) return; // splines: not done yet
    // EmitNewParticles @0x0097D8C0: the rate varies each frame.
    // The file's floats are not trusted: a rate past what the emitter can keep live (kMaxParticles) is taken as that,
    // so the counts below stay in an int's range.
    constexpr auto most = static_cast<float>(kMaxParticles);
    float rate = (visible_ ? rate_ : 0.0f) + random_signed() * e.emission_rate_variation;
    rate = std::isfinite(rate) ? std::clamp(rate, -most, most) : 0.0f;
    auto one = [&](float in_frame) {
        if (particles_.size() >= kMaxParticles) return false;
        M2Particle p;
        create(p, in_frame);
        particles_.push_back(p);
        return true;
    };
    if (e.flags & kBurst) {
        // The rate at once, when it turns on (CM2Model::AnimateParticleST): not again until it turns off.
        const bool on = visible_ && rate_ > 0.0f;
        if (on && !burst_fired_)
            for (int n = static_cast<int>(rate); n > 0 && one(0.0f); --n) {
            }
        burst_fired_ = on;
        return;
    }
    if (!visible_) return;
    accumulated_ += rate * dt;
    accumulated_ = std::isfinite(accumulated_) ? std::clamp(accumulated_, -most, most) : 0.0f;
    int count = static_cast<int>(accumulated_ + 0.5f);
    int emitted = 0;
    const glm::vec3 to(to_world[3]);
    const bool along = (e.flags & kAlongPath) && !(e.flags & kInEmitterFrame);
    for (; count > 0; --count) {
        if (along) {
            // Somewhere on the path the emitter moved this frame.
            glm::mat4 m = to_world;
            m[3] = glm::vec4(glm::mix(from, to, random_unit()), 1.0f);
            to_world_ = m;
        }
        if (!one(dt)) break;
        ++emitted;
    }
    to_world_ = to_world;
    accumulated_ -= static_cast<float>(emitted);
}

void M2EmitterRun::update(float dt, std::size_t sequence, std::uint32_t time, std::uint32_t global_time,
                          const glm::mat4& emitter_to_world, const SequenceBlend* blend) {
    if (dt <= 0.0f) return;
    const M2ParticleEmitter& e = *emitter_;
    const M2Model& m = *model_;
    // This frame's values (CM2Model::AnimateParticleST): a track with no keys keeps the value it had, and so does one
    // whose value is not a finite number (some converted models store NaN), where the client would place its
    // particles nowhere.
    auto take = [&](const M2Track<float>& t, float& value) {
        const float v = m2_sample(t, m, sequence, time, global_time, value, blend);
        if (std::isfinite(v)) value = v;
    };
    visible_ = emitting_ && m2_sample(e.visibility, m, sequence, time, global_time, 1.0f) != 0.0f;
    take(e.emission_rate, rate_);
    take(e.speed, speed_);
    take(e.variation, variation_);
    take(e.latitude, latitude_);
    take(e.longitude, longitude_);
    take(e.gravity, gravity_);
    take(e.life, life_);
    take(e.width, width_);
    take(e.length, length_);
    take(e.zsource, zsource_);
    if (std::fabs(zsource_) < 0.001f) zsource_ = 0.0f; // SetZsource @0x00978DA0

    const glm::vec3 origin(emitter_to_world[3]);
    velocity_ = placed_ ? (origin - last_origin_) / dt : glm::vec3(0.0f);
    const glm::vec3 from = placed_ ? last_origin_ : origin;
    to_world_ = emitter_to_world;
    emit(dt, emitter_to_world, from);
    last_origin_ = origin;
    placed_ = true;

    // Age and move each (StepUpdate @0x0097DD20, MoveParticle @0x00979BB0): the dead are dropped.
    const bool local = (e.flags & kInEmitterFrame) != 0;
    const bool die_behind = e.emitter_type == 2 && (e.flags & kDieBehind);
    std::size_t kept = 0;
    for (M2Particle& p : particles_) {
        p.age += dt;
        if (p.age >= life_of(p)) continue;
        if (e.wind_time > p.age) p.velocity += e.wind * dt;
        const glm::vec3 move = p.velocity * dt;
        p.position += move;
        p.position.z -= gravity_ * dt * dt * 0.5f;
        p.velocity.z -= gravity_ * dt;
        if (e.drag != 0.0f) p.velocity -= std::min(1.0f, dt * e.drag) * p.velocity;
        if (die_behind && glm::dot(local ? p.position : p.position - origin, move) > 0.0f) continue;
        // A model's tumble, about its own axes (MoveParticle @0x0097BDB0).
        if (const float rate = glm::length(p.tumble); rate > 0.0001f)
            p.orientation = glm::normalize(p.orientation * glm::angleAxis(rate * dt, p.tumble / rate));
        particles_[kept++] = p;
    }
    particles_.resize(kept);
}

std::optional<float> M2EmitterRun::twinkle_of(const M2Particle& p) const {
    const M2ParticleEmitter& e = *emitter_;
    // Twinkling (BuildVertex @0x0097BE80): a random number for the particle at this moment hides it when over the
    // on-off share, and scales it from the least twinkle scale up to the most.
    const float twinkle_span = e.twinkle_scale_max - e.twinkle_scale_min;
    float twinkle = 0.0f;
    if (e.twinkle_on_off < 1.0f || twinkle_span != 0.0f) {
        // Only the step's low 7 bits are used; a crafted rate is held where the cast stays defined.
        const float steps = e.twinkle_fps * p.age;
        const float held = std::isfinite(steps) ? std::clamp(steps, 0.0f, 16777216.0f) : 0.0f;
        const auto step = static_cast<std::uint32_t>(held);
        twinkle = seeded_unit(p.seed, 1000 + (step & 127));
    }
    if (e.twinkle_on_off < 1.0f && e.twinkle_on_off < twinkle) return std::nullopt;
    return twinkle * twinkle_span + e.twinkle_scale_min;
}

std::optional<M2ParticleModelLook> M2EmitterRun::model_look(const M2Particle& p) const {
    const M2ParticleEmitter& e = *emitter_;
    const auto twinkle = twinkle_of(p);
    if (!twinkle) return std::nullopt;
    // Its colour and alpha tint the model; its size track sizes it, x and y, and z by their mean (no size
    // variation, unlike a quad's). In the world it is sized with the model by flag 0x20; in the emitter's frame,
    // with the frame.
    const float t = p.age / life_of(p);
    M2ParticleModelLook out;
    const glm::vec3 rgb = m2_life_sample(e.color, t, glm::vec3(255.0f)) / 255.0f;
    out.color = glm::vec4(glm::clamp(rgb, 0.0f, 1.0f), std::clamp(m2_life_sample(e.alpha, t, 1.0f), 0.0f, 1.0f));
    glm::vec2 scale = m2_life_sample(e.scale, t, glm::vec2(1.0f)) * *twinkle;
    const bool local = (e.flags & kInEmitterFrame) != 0;
    if (!local && (e.flags & kScaleWithModel)) scale *= glm::length(glm::vec3(to_world_[0]));
    out.transform = glm::translate(glm::mat4(1.0f), p.position) * glm::mat4_cast(p.orientation) *
                    glm::scale(glm::mat4(1.0f), glm::vec3(scale.x, scale.y, (scale.x + scale.y) * 0.5f));
    if (local) out.transform = to_world_ * out.transform;
    return out;
}

std::optional<M2ParticleLook> M2EmitterRun::look(const M2Particle& p) const {
    const M2ParticleEmitter& e = *emitter_;
    const auto twinkle = twinkle_of(p);
    if (!twinkle) return std::nullopt;

    // The life tracks (InterpolateAllTracks @0x00979E90).
    const float t = p.age / life_of(p);
    M2ParticleLook out;
    const glm::vec3 rgb = m2_life_sample(e.color, t, glm::vec3(255.0f)) / 255.0f;
    out.color = glm::vec4(glm::clamp(rgb, 0.0f, 1.0f), std::clamp(m2_life_sample(e.alpha, t, 1.0f), 0.0f, 1.0f));
    glm::vec2 scale = m2_life_sample(e.scale, t, glm::vec2(1.0f));
    if (e.flags & kScaleXYApart) {
        const float vy = seeded_signed(p.seed, 1);
        const float sx = seeded_signed(p.seed, 2) * e.scale_variation.x + 1.0f;
        const float sy = std::max(0.0001f, e.scale_variation.y * vy + 1.0f);
        scale.x *= sx <= 0.0001f ? 0.0001f : sx;
        scale.y *= sy;
    } else {
        scale *= std::max(0.0001f, seeded_signed(p.seed, 1) * e.scale_variation.x + 1.0f);
    }
    scale *= *twinkle;
    if (e.flags & kScaleWithModel) scale *= glm::length(glm::vec3(to_world_[0]));
    out.half_size = scale;

    const std::uint32_t cells = std::max<std::uint32_t>(1, std::uint32_t{e.rows} * e.cols);
    if (!e.head_cell.times.empty())
        out.head_cell = static_cast<std::uint32_t>(std::lround(std::max(0.0f, m2_life_sample(e.head_cell, t, 0.0f))));
    else if ((e.flags & kRandomCell) && cells > 1)
        out.head_cell = seeded(p.seed, 3) % cells;
    if (!e.tail_cell.times.empty())
        out.tail_cell = static_cast<std::uint32_t>(std::lround(std::max(0.0f, m2_life_sample(e.tail_cell, t, 0.0f))));
    out.head_cell %= cells;
    out.tail_cell %= cells;

    // The spin (RandomizeSpin @0x0097A130): the particle's own start and rate, by its seed.
    const float start = e.initial_spin + (e.initial_spin_variation != 0.0f
                                              ? seeded_signed(p.seed, 4) * e.initial_spin_variation
                                              : 0.0f);
    const float rate = e.spin + (e.spin_variation != 0.0f ? seeded_signed(p.seed, 5) * e.spin_variation : 0.0f);
    out.spin = p.age * rate + start;

    if (e.flags & kTail) {
        out.tail_length = e.tail_length;
        if ((e.flags & kClampTail) && out.tail_length > p.age) out.tail_length = p.age;
    }
    if (e.flags & kInEmitterFrame) {
        out.position = glm::vec3(to_world_ * glm::vec4(p.position, 1.0f));
        out.velocity = glm::mat3(to_world_) * p.velocity;
    } else {
        out.position = p.position;
        out.velocity = p.velocity;
    }
    return out;
}

glm::mat4 m2_ribbon_matrix(const M2Ribbon& r, const std::vector<glm::mat4>& bones) {
    const glm::mat4 bone = r.bone < bones.size() ? bones[r.bone] : glm::mat4(1.0f);
    return bone * glm::translate(glm::mat4(1.0f), r.position);
}

M2RibbonRun::M2RibbonRun(const M2Model& model, std::size_t index)
    : model_(&model), ribbon_(&model.ribbons.at(index)) {
    // CRibbonEmitter::Initialize @0x009808A0: whole edges a second, a lifetime of at least a quarter of a second, and
    // room for the edges of a lifetime and two more.
    const float per_second = ribbon_->edges_per_second;
    per_second_ = std::isfinite(per_second) ? std::ceil(std::max(per_second, 0.0f)) : 0.0f;
    lifetime_ = std::isfinite(ribbon_->edge_lifetime) ? std::max(ribbon_->edge_lifetime, 0.25f) : 0.25f;
    constexpr float kMostEdges = 4096.0f;
    capacity_ = static_cast<std::size_t>(std::min(std::ceil(per_second_ * lifetime_) + 2.0f, kMostEdges));
    set_slot(0);
}

void M2RibbonRun::set_emitting(bool on) {
    emitting_ = on;
    if (!on) placed_ = false; // as SetUserEnabled: started again from where the point is
}

void M2RibbonRun::set_slot(std::uint32_t slot) {
    // ConvertTexSlotToTexCoords @0x0097F510: the slot's cell, row by row, of the whole texture.
    const std::uint32_t cols = std::max<std::uint32_t>(ribbon_->cols, 1);
    const std::uint32_t rows = std::max<std::uint32_t>(ribbon_->rows, 1);
    slot_ = slot;
    cell_u_ = 1.0f / static_cast<float>(cols);
    cell_v_ = 1.0f / static_cast<float>(rows);
    cell_u0_ = static_cast<float>(slot % cols) * cell_u_;
    cell_v0_ = static_cast<float>(slot / cols) * cell_v_;
}

M2RibbonEdge M2RibbonRun::edge_at(float t) const {
    // InterpEdge @0x0097FEF0 with InitInterpDeltas @0x0097F700: each side runs from last frame's end to this one's,
    // bent along the point's z axis at both ends by the distance moved.
    const float s = 1.0f - t;
    const float distance = glm::length(now_.position - last_.position);
    const glm::vec3 start_tangent = last_.along * distance, end_tangent = now_.along * distance;
    auto side = [&](const glm::vec3& start, const glm::vec3& end) {
        return (end - s * end_tangent) * t + (start + t * start_tangent) * s;
    };
    M2RibbonEdge e;
    e.below = side(last_.position - last_.up * below_, now_.position - now_.up * below_);
    e.above = side(last_.position + last_.up * above_, now_.position + now_.up * above_);
    e.color = glm::vec4(color_, alpha_);
    return e;
}

void M2RibbonRun::update(float dt, std::size_t sequence, std::uint32_t time, std::uint32_t global_time,
                         const glm::mat4& ribbon_to_world, const SequenceBlend* from) {
    const M2Ribbon& r = *ribbon_;
    // The tracks (CM2Model::AnimateMT): a track without keys keeps the value it had.
    color_ = m2_sample(r.color, *model_, sequence, time, global_time, color_, from);
    alpha_ = m2_sample(r.alpha, *model_, sequence, time, global_time, alpha_, from);
    above_ = m2_sample(r.height_above, *model_, sequence, time, global_time, above_, from);
    below_ = m2_sample(r.height_below, *model_, sequence, time, global_time, below_, from);
    const float slot = m2_sample(r.texture_slot, *model_, sequence, time, global_time, static_cast<float>(slot_));
    if (std::isfinite(slot) && slot >= 0.0f && static_cast<std::uint32_t>(slot) != slot_)
        set_slot(static_cast<std::uint32_t>(slot));
    visibility_ = m2_sample(r.visibility, *model_, sequence, time, global_time, visibility_);
    const bool shown = visibility_ != 0.0f;
    if (!shown) placed_ = false; // SetDataEnabled(0): started again from where the point is

    // SetPos @0x0097F940: the point's place, its y axis (up) and its z axis (along), unnormalised, as the matrix has
    // them.
    if (shown && emitting_) {
        Frame f;
        f.position = glm::vec3(ribbon_to_world[3]);
        f.up = glm::vec3(ribbon_to_world[1]);
        f.along = glm::vec3(ribbon_to_world[2]);
        if (placed_) {
            last_ = now_;
        } else {
            last_ = f;
            fraction_ = 0.0f;
            placed_ = true;
        }
        now_ = f;
    }

    // Update @0x00980090. The first update steps one edge's time, not the frame's.
    float step = dt;
    if (!started_ && per_second_ > 0.0f) step = 1.0f / per_second_ + 0.0001f;
    started_ = true;
    if (!(step >= 0.0f)) step = 0.0f;
    step = std::min(step, lifetime_);

    while (!edges_.empty() && edges_.front().age + step > lifetime_) edges_.pop_front();

    if (shown && emitting_ && placed_) {
        const float owed = step * per_second_ + fraction_;
        if (owed >= 1.0f) {
            // The edges left this frame, evenly between last frame's place and this one's, each as old as the time
            // since it passed.
            const float span = owed - fraction_;
            const auto count = static_cast<std::size_t>(std::floor(owed));
            for (std::size_t k = 1; k <= count; ++k) {
                const float t = (static_cast<float>(k) - fraction_) / span;
                M2RibbonEdge e = edge_at(t);
                e.age = -t * step; // aged by `step` below
                edges_.push_back(e);
                if (edges_.size() + 1 > capacity_) edges_.pop_front();
            }
        }
        fraction_ = owed - std::floor(owed);
        head_ = edge_at(1.0f);
        head_.age = 0.0f;
    }

    // The edges fall with gravity and age (the newest, at the point, does neither).
    for (M2RibbonEdge& e : edges_) {
        const float drop = (e.age * 2.0f + step) * r.gravity * step;
        e.below.z += drop;
        e.above.z += drop;
        e.age += step;
    }
}

std::vector<M2RibbonEdge> M2RibbonRun::strip() const {
    std::vector<M2RibbonEdge> out;
    if (edges_.empty()) return out;
    out.reserve(edges_.size() + 1);
    out.assign(edges_.begin(), edges_.end());
    out.push_back(head_);
    return out;
}

} // namespace hailstone::assets
