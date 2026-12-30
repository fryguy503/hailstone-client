#include "render/particle_build.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <string_view>

#include "core/worker_pool.h"
#include "game/particles.h"
#include "render/culling.h"
#include "render/light_grid.h"
#include "render/scene_lighting.h"

namespace hailstone::render {

namespace {

// An extension's mesh layer whose texture repeats (EmitterDefinition::wrap): across, up and down. The shader wraps
// its coordinates; every other particle's are clamped by the sampler.
std::uint32_t wrap_bits(const assets::EmitterDefinition& d) {
    return ((d.wrap & 1u) ? kParticleWrapUBit : 0u) | ((d.wrap & 2u) ? kParticleWrapVBit : 0u);
}

glm::vec3 to_linear(const glm::vec3& c) {
    auto one = [](float v) {
        v = std::max(v, 0.0f);
        return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    };
    return {one(c.r), one(c.g), one(c.b)};
}

// shaders/lighting.glsl light_pool.
float light_pool(float d2, float r) {
    float window = 1.0f - std::min(d2 / (r * r), 1.0f);
    float core = std::clamp(r * 0.2f, 8.0f, 16.0f);
    return window * core * core / (core * core + d2);
}

constexpr std::uint32_t kMoteCells = 343;

// Additive smoke (the Luclin chimneys' CSMOKE.DDS): light the smoke scatters, not light of its own; the modern
// lighting lights it as the alpha-blended smoke, so it does not glow at night.
bool scatters_light(std::string_view texture) {
    // Case-blind search without a lowered copy (asked once per lit definition each frame).
    constexpr std::string_view kSmoke = "smoke";
    const auto it = std::search(texture.begin(), texture.end(), kSmoke.begin(), kSmoke.end(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == static_cast<unsigned char>(b);
    });
    return it != texture.end();
}

} // namespace

std::uint32_t grown_particle_vertices(std::uint32_t capacity, std::uint32_t needed) {
    return rhi::grown_vertices(capacity, needed, ParticleStreamBuilder::kMaxVertices);
}

void ParticleLampGrid::set_strength(float value) {
    if (value == strength) return;
    if (value > 0.0f) {
        linear.resize(lights.size());
        for (std::size_t i = 0; i < lights.size(); ++i) linear[i] = to_linear(lights[i].color * value);
    }
    strength = value;
}

ParticleLight::ParticleLight(const SceneLighting& l, const ParticleLampGrid* grid)
    : base_(glm::mix(glm::vec3(l.ground), glm::vec3(l.sky), 0.65f) + glm::vec3(l.light) * 0.3f +
            to_linear(glm::vec3(l.special_ambient))),
      floor_(l.params.w), camera_(l.camera), range_(l.carried.z), stacking_(l.carried.y) {
    // The grid replaces just the static tail. An unbound or empty grid uses the camera list as before.
    const bool local = grid && grid->grid.width;
    if (local && grid->strength > 0.0f) grid_ = grid;
    const float requested = local ? std::min(l.params.y, l.params.z) : l.params.y;
    const int count = std::min(static_cast<int>(requested + 0.5f), static_cast<int>(kMaxSceneLights));
    lights_.reserve(static_cast<std::size_t>(std::max(count, 0)));
    for (int i = 0; i < count; ++i) {
        const GpuPointLight& pl = l.lights[static_cast<std::size_t>(i)];
        if (pl.position_radius.w <= 0.0f) continue;
        if (static_cast<float>(i) + 0.5f < l.carried.x) ++carried_;
        lights_.push_back({glm::vec3(pl.position_radius), pl.position_radius.w, to_linear(glm::vec3(pl.color))});
    }
}

glm::vec3 ParticleLight::at(const glm::vec3& p) const {
    glm::vec3 light = base_;
    glm::vec3 sum(0.0f), top(0.0f);
    for (std::size_t i = 0; i < lights_.size(); ++i) {
        const auto& pl = lights_[i];
        glm::vec3 d = pl.position - p;
        float d2 = glm::dot(d, d);
        if (d2 >= pl.radius * pl.radius) continue;
        const auto color = pl.color * (2.5f * 0.5f * light_pool(d2, pl.radius));
        if (i < carried_) {
            sum += color;
            top = glm::max(top, color);
        } else {
            light += color;
        }
    }
    // shaders/lighting.glsl carried_light_total: per-channel brightest, then a share of the rest.
    if (carried_) light += top + (sum - top) * stacking_;
    if (grid_) {
        for (auto index : grid_->grid.at(p)) {
            const auto& lamp = grid_->lights[index];
            const glm::vec3 delta = lamp.position - p;
            const float d2 = glm::dot(delta, delta);
            if (d2 >= lamp.radius * lamp.radius) continue;
            const glm::vec3 eye = lamp.position - camera_;
            const float reach = range_ + lamp.radius;
            if (glm::dot(eye, eye) > reach * reach) continue;
            light += grid_->linear[index] * (2.5f * 0.5f * light_pool(d2, lamp.radius));
        }
    }
    return glm::max(light, glm::vec3(floor_));
}

// shaders/lighting.glsl apply_haze at `p`, taken per particle: what shows through, the colour in front, and under
// water what the water absorbs on the way.
ParticleHaze haze_at(const SceneLighting& l, const glm::vec3& p) {
    ParticleHaze h;
    if (l.haze.z < 0.5f) return h;
    glm::vec3 d = p - glm::vec3(l.camera);
    float dist = glm::length(d);
    if (l.haze.z > 1.5f) h.absorb = glm::exp(-dist * glm::vec3(0.018f, 0.006f, 0.004f));
    float x = dist * l.haze.x;
    h.through = std::exp(-3.5f * x * x * std::exp(-std::max(d.z, 0.0f) * l.haze.y));
    glm::vec3 dir = d / std::max(dist, 1e-4f);
    float glow = std::pow(std::max(glm::dot(dir, glm::vec3(l.to_light)), 0.0f), 6.0f) * l.haze.w;
    h.color = glm::vec3(l.haze_color) + glm::vec3(l.light) * glow * 0.25f;
    return h;
}

std::uint32_t ParticleStreamBuilder::build(const ParticleStreamScene& s, const game::ParticleSystem& particles,
                                           const Look& look_up, const Room& room,
                                           std::vector<ParticleBatch>& batches) {
    ParticleVertex* out = nullptr;
    const glm::mat4& view_proj = s.view_proj;
    const glm::mat4& view = s.view;
    const float glow = s.glow;
    const std::span<const std::uint8_t> hidden = s.hidden;
    const SceneLighting* modern = s.modern;
    const bool motes = s.motes && modern;
    // Camera axes from the view matrix (rows of its rotation), and the eye (its translation undone).
    glm::vec3 right(view[0][0], view[1][0], view[2][0]);
    glm::vec3 up(view[0][1], view[1][1], view[2][1]);
    const glm::vec3 eye = -glm::transpose(glm::mat3(view)) * glm::vec3(view[3]);
    std::uint32_t count = 0;
    const glm::vec3 forward = glm::cross(up, right);
    // One particle's quad, its six vertices at `dst`: the corners top-left, top-right, bottom-right, bottom-left
    // (particle_corners), the depth offset (+0xd0) taking it that much nearer along the view (the DLL subtracts it
    // from the view depth before projecting, so it keeps its place on the screen and its pixels grow). False when it
    // shows nothing. Called on the workers: it reads only what is shared and writes only `dst`.
    auto quad = [&](ParticleVertex* dst, const game::Particle& p, std::uint32_t tex, glm::uvec2 grid,
                    std::uint32_t atlas_frame, bool rows_bottom_up, const glm::vec4& shade, const glm::vec4& haze,
                    std::uint32_t billboard, float depth_offset) {
        if (billboard == game::kTriangleBillboard) {
            // An extension's mesh triangle (game/effect_hooks.h): its own corners and texture coordinates, then three
            // vertices at one point (no pixel) to fill the quad's six. `dst` is mapped memory meant for writing in
            // order (often write-combined, across the bus): each vertex is made here and written, never read back.
            const ParticleVertex first{p.position + p.axes[0], p.uvs[0], p.color, tex, shade, haze};
            dst[0] = first;
            for (std::size_t i = 1; i < 3; ++i)
                dst[i] = ParticleVertex{p.position + p.axes[static_cast<glm::length_t>(i)], p.uvs[i], p.color, tex, shade,
                                   haze};
            dst[3] = first;
            dst[4] = first;
            dst[5] = first;
            return true;
        }
        std::array<glm::vec3, 4> corners;
        if (!particle_corners(p, billboard, right, up, corners)) return false;
        if (depth_offset != 0.0f) {
            const float z = glm::dot(p.position - eye, forward);
            if (z > 0.0f) {
                const float k = (z - depth_offset) / z;
                if (k <= 0.0f) return false;
                for (auto& v : corners) v = eye + (v - eye) * k;
            }
        }
        glm::vec2 cell(static_cast<float>(atlas_frame % grid.x), static_cast<float>(atlas_frame / grid.x));
        glm::vec2 cs(1.0f / static_cast<float>(grid.x), 1.0f / static_cast<float>(grid.y));
        if (billboard == game::kTailBillboard) {
            // Corners 0 and 1 at the far end (u 1), 2 and 3 at the particle (u 0); v across, 0 on the left.
            auto t = [&](int i, glm::vec2 uv) {
                return ParticleVertex{corners[static_cast<std::size_t>(i)], (cell + uv) * cs, p.color, tex, shade, haze};
            };
            // Made here and written, as above: the shared corners are not read back from `dst`.
            const ParticleVertex far_left = t(0, {1.0f, 0.0f});
            const ParticleVertex near_right = t(2, {0.0f, 1.0f});
            dst[0] = far_left;
            dst[1] = t(1, {1.0f, 1.0f});
            dst[2] = near_right;
            dst[3] = far_left;
            dst[4] = near_right;
            dst[5] = t(3, {0.0f, 0.0f});
            return true;
        }
        auto v = [&](int i, float u, bool top) {
            float row = (top != rows_bottom_up) ? 0.0f : 1.0f;
            return ParticleVertex{corners[static_cast<std::size_t>(i)], (cell + glm::vec2(u, row)) * cs, p.color, tex, shade,
                             haze};
        };
        dst[0] = v(0, 0.0f, true);
        dst[1] = v(1, 1.0f, true);
        dst[2] = v(2, 1.0f, false);
        dst[3] = v(0, 0.0f, true);
        dst[4] = v(2, 1.0f, false);
        dst[5] = v(3, 0.0f, false);
        return true;
    };
    // In place of a quad that shows nothing after its place in the buffer was given out (the places are given out
    // before the quads are built, so the workers can build them at once): six vertices at one point draw no pixel.
    auto empty_quad = [](ParticleVertex* dst) {
        const ParticleVertex none{glm::vec3(0.0f), glm::vec2(0.0f), glm::vec4(0.0f), 0u, glm::vec4(0.0f), glm::vec4(0.0f)};
        for (int i = 0; i < 6; ++i) dst[i] = none;
    };
    // The classic lighting draws what the DLL draws: nothing nearer than 2 units or beyond 500 along the view
    // (0x100721d2: the camera's far distance, at most 500). A preview instead uses its own close camera and clip planes.
    auto classic_in_range = [&](const game::Particle& p) {
        const float z = glm::dot(p.position - eye, forward);
        return s.scene ? z >= 2.0f && z <= 500.0f : z > 0.0f;
    };
    auto extent = [](const game::Particle& p) { return std::max(p.width, p.length); };
    batches.clear();
    // Only what can show: a particle outside the camera's view is not lit, sorted or built (it was, every one of
    // them, every frame).
    const Frustum frustum = frustum_from(view_proj);
    // The definitions' texture slots and flipbook grids (the owner's, through `look`), asked for once a frame on this
    // thread before the workers read them (looks[definition]).
    std::vector<const ParticleDefinitionLook*>& looks = looks_;
    looks.assign(particles.definitions().size(), nullptr);
    auto look = [&](std::size_t definition) -> const ParticleDefinitionLook& {
        if (!looks[definition]) looks[definition] = &look_up(definition);
        return *looks[definition];
    };
    const auto& emitters = particles.emitters();
    const auto& definitions = particles.definitions();
    const bool spell_limited = s.spell_fill.limited;
    if (!spell_limited) spell_budget_.reset();
    if (modern) {
        // Every particle in one stream, back to front by distance (the nearest kept when there are too many).
        const glm::vec3 camera(modern->camera);
        std::vector<OrderItem>& order = order_;
        // Gathered on the workers: each emitter's particles in view counted, their places given out in the emitters'
        // order, then written there (the order the sort starts from is the one a single pass would give).
        auto modern_shows = [&](const game::Particle& p) {
            return !p.hidden && particle_in_view(frustum, p.position, extent(p), p.height, p.size_factor);
        };
        std::vector<std::uint32_t>& counts = emitter_quads_;
        std::vector<std::uint32_t>& firsts = emitter_firsts_;
        counts.assign(emitters.size(), 0);
        firsts.assign(emitters.size(), 0);
        if (spell_limited) emitter_fill_.assign(emitters.size(), 0.0f);
        core::parallel_for_nested(emitters.size(), kEmitterGrain, [&](std::size_t begin, std::size_t end) {
            for (std::size_t ei = begin; ei < end; ++ei) {
                if (ei < hidden.size() && hidden[ei]) continue;
                const bool counted = spell_limited && emitters[ei].key.spell_group().has_value();
                const auto& d = definitions[emitters[ei].definition];
                std::uint32_t n = 0;
                float share = 0.0f;
                for (const auto& p : emitters[ei].particles) {
                    if (!modern_shows(p)) continue;
                    ++n;
                    if (counted)
                        share += particle_screen_share(p, d.billboard, d.depth_offset, right, up, eye, view_proj);
                }
                counts[ei] = n;
                if (counted) emitter_fill_[ei] = share;
            }
        });
        std::size_t total = 0;
        for (std::size_t ei = 0; ei < emitters.size(); ++ei) {
            firsts[ei] = static_cast<std::uint32_t>(total);
            total += counts[ei];
        }
        if (spell_limited)
            spell_budget_.step(s.spell_fill, emitters, std::span<const std::uint32_t>(counts),
                               std::span<const float>(emitter_fill_));
        // The two passes test each particle apart, maybe on different threads: an emitter writes no more than its
        // count, and a slot it leaves (a test that came out the other way) is dropped below.
        constexpr std::uint32_t kUnwritten = 0xffffffffu;
        const bool spell_cut = spell_limited && spell_budget_.cuts();
        order.assign(total, OrderItem{0.0f, kUnwritten, 0});
        core::parallel_for_nested(emitters.size(), kEmitterGrain, [&](std::size_t begin, std::size_t end) {
            for (std::size_t ei = begin; ei < end; ++ei) {
                if (counts[ei] == 0) continue;
                const auto& ps = emitters[ei].particles;
                OrderItem* dst = order.data() + firsts[ei];
                OrderItem* const dst_end = dst + counts[ei];
                const float keep = spell_limited ? spell_budget_.keep(ei) : 1.0f;
                const bool cut = spell_cut && keep < 1.0f;
                const float upper = cut ? spell_keep_upper(keep) : 1.0f;
                for (std::size_t pi = 0; pi < ps.size() && dst != dst_end; ++pi) {
                    const auto& p = ps[pi];
                    if (!modern_shows(p)) continue;
                    if (cut && p.rank >= upper) continue;
                    glm::vec3 d = p.position - camera;
                    *dst++ = {glm::dot(d, d), static_cast<std::uint32_t>(ei), static_cast<std::uint32_t>(pi)};
                }
            }
        });
        std::erase_if(order, [](const OrderItem& item) { return item.emitter == kUnwritten; });
        keep_nearest_back_to_front(order, kMaxVertices / 6);
        const std::uint32_t needed = static_cast<std::uint32_t>(
            std::min(order.size() * 6 + (motes ? std::size_t{kMoteCells * 6} : 0) + s.glows.size() * 6,
                     std::size_t{kMaxVertices}));
        if (needed == 0) return 0;
        out = room(needed);
        if (!out) return 0;
        // Light sources stay unlit; the haze takes away their light. Smoke and dust are lit and hazed. Each
        // definition's look and lit flag first, here; then every item's quad at its own place, on the workers.
        std::vector<std::int8_t>& lit_by_definition = lit_by_definition_;
        lit_by_definition.assign(definitions.size(), -1);
        for (const OrderItem& item : order) {
            const auto definition = emitters[item.emitter].definition;
            look(definition);
            std::int8_t& lit = lit_by_definition[definition];
            if (lit < 0) lit = !definitions[definition].additive || scatters_light(definitions[definition].texture) ? 1 : 0;
        }
        const ParticleLight scene_light(*modern, s.lamps);
        core::parallel_for_nested(order.size(), kQuadGrain, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) {
                const OrderItem& item = order[i];
                ParticleVertex* dst = out + i * 6;
                const auto& e = emitters[item.emitter];
                const auto& d = definitions[e.definition];
                const auto& p = e.particles[item.particle];
                const ParticleDefinitionLook& dl = *looks[e.definition];
                const ParticleFrameLook& fl = dl.frames[p.frame % dl.frames.size()];
                if (fl.skip) {
                    empty_quad(dst);
                    continue;
                }
                ParticleHaze h = haze_at(*modern, p.position);
                glm::vec3 light = (lit_by_definition[e.definition] ? scene_light.at(p.position) : glm::vec3(glow)) * h.absorb;
                // It fades into the scene over a quarter of its size.
                float soft = std::max(p.width, p.height) * p.size_factor * 0.25f;
                std::uint32_t tex = (fl.tex + s.texture_base) | (d.additive ? kParticleAdditiveBit : 0u) | wrap_bits(d);
                // A flat one lying on what it meets (a rune circle on the ground) would fade away whole: it fades
                // over a quarter unit.
                if (d.billboard == 2 || d.billboard == game::kWorldBasisBillboard ||
                    d.billboard == game::kTriangleBillboard)
                    soft = 0.25f;
                const float keep = spell_limited ? spell_budget_.keep(item.emitter) : 1.0f;
                const float alpha = keep < 1.0f ? spell_keep_alpha(p.rank, keep) : 1.0f;
                game::Particle faded;
                const game::Particle* drawn = &p;
                if (alpha < 1.0f) {
                    faded = p;
                    faded.color.a *= alpha;
                    drawn = &faded;
                }
                if (!quad(dst, *drawn, tex, dl.grid, dl.separate_frames ? 0u : p.frame, fl.rows_bottom_up,
                          glm::vec4(light, std::max(soft, 0.25f)), glm::vec4(h.color, h.through), d.billboard,
                          d.depth_offset))
                    empty_quad(dst);
            }
        });
        count = static_cast<std::uint32_t>(order.size() * 6);
        if (motes) {
            // One slowly drifting mote per world cell. Fade well before the
            // edge of the neighbourhood. Real particles always get room first.
            const auto origin = glm::floor(camera / 6.0f);
            const float t = modern->time.x * (6.2831853f / 1024.0f);
            for (unsigned i = 0; i < kMoteCells && count + 6 <= kMaxVertices; ++i) {
                const auto cell = origin + glm::vec3(i % 7, (i / 7) % 7, i / 49) - 3.0f;
                const auto seed = glm::fract(glm::vec3(glm::dot(cell, glm::vec3(0.13f, 0.53f, 0.39f)),
                                                        glm::dot(cell, glm::vec3(0.44f, 0.29f, 0.17f)),
                                                        glm::dot(cell, glm::vec3(0.72f, 0.19f, 0.63f))));
                game::Particle mote;
                mote.position = (cell + seed) * 6.0f + glm::sin(seed * 6.28f + t * glm::vec3(43, 57, 71));
                float dist = glm::distance(mote.position, camera);
                if (dist >= 16.0f || !particle_in_view(frustum, mote.position, 0.05f, 0.05f, 1.0f)) continue;
                mote.width = mote.height = 0.025f + 0.02f * seed.x;
                mote.color.a = 0.32f * (1.0f - glm::smoothstep(8.0f, 16.0f, dist));
                const auto tint = glm::vec3(1.0f, 0.92f, 0.75f) * (scene_light.at(mote.position) + 0.04f);
                if (quad(out + count, mote, s.texture_base | kParticleMoteBit | kParticleAdditiveBit, glm::uvec2(1), 0, false, glm::vec4(tint, 0.25f),
                         glm::vec4(1.0f), 0, 0.0f)) count += 6;
            }
        }
        // What a pixel covers a unit away: a glow is drawn no narrower than kNightGlowPixels of them.
        const float across = glm::length(glm::vec3(view_proj[0][1], view_proj[1][1], view_proj[2][1]));
        const float pixel = across > 0.0f ? 2.0f * modern->screen.w / across : 0.0f;
        for (const auto& g : s.glows) {
            if (count + 6 > needed) break;
            const float least = kNightGlowPixels * pixel * glm::dot(g.position - eye, forward);
            game::Particle dot;
            dot.position = g.position;
            dot.width = dot.height = std::max(g.size, least);
            if (!particle_in_view(frustum, dot.position, dot.width, dot.height, 1.0f)) continue;
            dot.color.a = g.alpha * g.size / dot.width;
            const ParticleHaze h = haze_at(*modern, dot.position);
            if (quad(out + count, dot, s.texture_base | kParticleMoteBit | kParticleAdditiveBit, glm::uvec2(1), 0,
                     false, glm::vec4(g.light * h.absorb, std::max(dot.width * 0.25f, 0.25f)),
                     glm::vec4(h.color, h.through), 0, 0.0f))
                count += 6;
        }
        if (count > 0) batches.push_back({0, count, -1});
    } else {
        // Each emitter's particles that show, counted on the workers; their places in the buffer given out here in
        // the emitters' order, up to the buffer's size; then their quads built on the workers.
        auto shows = [&](const game::Particle& p, const ParticleDefinitionLook& dl) {
            return !p.hidden && classic_in_range(p) &&
                   particle_in_view(frustum, p.position, extent(p), p.height, p.size_factor) &&
                   !dl.frames[p.frame % dl.frames.size()].skip;
        };
        for (std::size_t ei = 0; ei < emitters.size(); ++ei)
            if (!(ei < hidden.size() && hidden[ei]) && !emitters[ei].particles.empty()) look(emitters[ei].definition);
        std::vector<std::uint32_t>& quads = emitter_quads_;
        std::vector<std::uint32_t>& firsts = emitter_firsts_;
        quads.assign(emitters.size(), 0);
        firsts.assign(emitters.size(), 0);
        if (spell_limited) emitter_fill_.assign(emitters.size(), 0.0f);
        core::parallel_for_nested(emitters.size(), kEmitterGrain, [&](std::size_t begin, std::size_t end) {
            for (std::size_t ei = begin; ei < end; ++ei) {
                const auto& e = emitters[ei];
                if ((ei < hidden.size() && hidden[ei]) || e.particles.empty()) continue;
                const ParticleDefinitionLook& dl = *looks[e.definition];
                const bool counted = spell_limited && e.key.spell_group().has_value();
                const auto& d = definitions[e.definition];
                std::uint32_t n = 0;
                float share = 0.0f;
                for (const auto& p : e.particles)
                    if (shows(p, dl)) {
                        ++n;
                        if (counted)
                            share += particle_screen_share(p, d.billboard, d.depth_offset, right, up, eye, view_proj);
                    }
                quads[ei] = n;
                if (counted) emitter_fill_[ei] = share;
            }
        });
        if (spell_limited)
            spell_budget_.step(s.spell_fill, emitters, std::span<const std::uint32_t>(quads),
                               std::span<const float>(emitter_fill_));
        if (spell_limited && spell_budget_.cuts()) {
            core::parallel_for_nested(emitters.size(), kEmitterGrain, [&](std::size_t begin, std::size_t end) {
                for (std::size_t ei = begin; ei < end; ++ei) {
                    const auto& e = emitters[ei];
                    if ((ei < hidden.size() && hidden[ei]) || e.particles.empty()) continue;
                    const float keep = spell_budget_.keep(ei);
                    if (keep >= 1.0f) continue;
                    const ParticleDefinitionLook& dl = *looks[e.definition];
                    const float upper = spell_keep_upper(keep);
                    std::uint32_t n = 0;
                    for (const auto& p : e.particles)
                        if (shows(p, dl) && p.rank < upper) ++n;
                    quads[ei] = n;
                }
            });
        }
        for (std::size_t ei = 0; ei < emitters.size(); ++ei) {
            const std::uint32_t free_quads = (kMaxVertices - count) / 6;
            quads[ei] = std::min(quads[ei], free_quads);
            if (quads[ei] == 0) continue;
            firsts[ei] = count;
            // The DLL's particle render state (FUN_1009eec0(5)) turns depth writes off for every emitter, +0x64 or
            // not (its +0x64 branch turns them back on after its own draw, so the emitters after it in that list
            // write depth: not copied).
            batches.push_back({count, quads[ei] * 6, definitions[emitters[ei].definition].additive ? 1 : 0});
            count += quads[ei] * 6;
        }
        if (count == 0) return 0;
        out = room(count);
        if (!out) {
            batches.clear();
            return 0;
        }
        core::parallel_for_nested(emitters.size(), kEmitterGrain, [&](std::size_t begin, std::size_t end) {
            for (std::size_t ei = begin; ei < end; ++ei) {
                const std::uint32_t n = quads[ei];
                if (n == 0) continue;
                const auto& e = emitters[ei];
                const auto& d = definitions[e.definition];
                const ParticleDefinitionLook& dl = *looks[e.definition];
                const glm::vec4 shade(glm::vec3(d.additive ? glow : 1.0f), 0.0f);
                ParticleVertex* dst = out + firsts[ei];
                std::uint32_t written = 0;
                const float keep = spell_limited ? spell_budget_.keep(ei) : 1.0f;
                const bool cut = keep < 1.0f;
                const float upper = cut ? spell_keep_upper(keep) : 1.0f;
                for (const auto& p : e.particles) {
                    if (written == n) break;
                    if (!shows(p, dl)) continue;
                    if (cut && p.rank >= upper) continue;
                    const float alpha = cut ? spell_keep_alpha(p.rank, keep) : 1.0f;
                    const ParticleFrameLook& fl = dl.frames[p.frame % dl.frames.size()];
                    const auto texture = (fl.tex + s.texture_base) | (!s.scene && d.additive ? kParticleAdditiveBit : 0u) | wrap_bits(d);
                    game::Particle faded;
                    const game::Particle* drawn = &p;
                    if (alpha < 1.0f) {
                        faded = p;
                        faded.color.a *= alpha;
                        drawn = &faded;
                    }
                    if (!quad(dst + written * 6, *drawn, texture, dl.grid, dl.separate_frames ? 0u : p.frame,
                              fl.rows_bottom_up, shade, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f), d.billboard, d.depth_offset))
                        empty_quad(dst + written * 6);
                    ++written;
                }
            }
        });
    }    return count;
}

bool particles_in_view(const game::ParticleSystem& particles, const glm::mat4& view_proj,
                       std::span<const std::uint8_t> hidden) {
    const Frustum frustum = frustum_from(view_proj);
    const auto& emitters = particles.emitters();
    for (std::size_t i = 0; i < emitters.size(); ++i) {
        if (i < hidden.size() && hidden[i]) continue;
        for (const auto& p : emitters[i].particles)
            if (!p.hidden && particle_in_view(frustum, p.position, std::max(p.width, p.length), p.height, p.size_factor))
                return true;
    }
    return false;
}

} // namespace hailstone::render
