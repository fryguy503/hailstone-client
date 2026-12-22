#include "game/m2_effects.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <system_error>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/pack_kept.h"
#include "assets/file_ids.h"
#include "assets/m2/m2_models.h"
#include "assets/m2/m2_particles.h"
#include "assets/m2/m2_spells.h"
#include "assets/mpq/mpq_archive_set.h"
#include "assets/texture_overrides.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "core/path_utf8.h"

namespace hailstone::game {

namespace {

using assets::M2Model;
namespace Flags = assets::M2ParticleFlags;

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string base_name(std::string_view name) {
    if (const auto slash = name.find_last_of("\\/"); slash != std::string_view::npos) name.remove_prefix(slash + 1);
    return std::string(name);
}

// The file of `dir` named `name` in any case, or nullopt.
std::optional<std::filesystem::path> file_in(const std::filesystem::path& dir, std::string_view name) {
    std::error_code ec;
    const std::string want = lower(name);
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec) && lower(path_utf8(it->path().filename())) == want) return it->path();
    return std::nullopt;
}

std::optional<std::filesystem::path> folder_in(const std::filesystem::path& dir, std::string_view name) {
    std::error_code ec;
    const std::string want = lower(name);
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_directory(ec) && lower(path_utf8(it->path().filename())) == want) return it->path();
    return std::nullopt;
}

// What of a model's mesh an effect draws, worked out once when it starts, not each frame: its textures' names in
// lower case, which batches are drawn at all, and the model's vertices those use (the only ones posed).
struct MeshPlan {
    std::vector<std::string> names;      // by texture
    std::vector<std::uint8_t> batches;   // by the skin's batch: 1 drawn
    std::vector<std::uint32_t> vertices; // into M2Model::vertices, in order
};

// `m`'s plan with its skin `s` (null: no mesh). A batch is drawn when its texture is a file and it does not modulate
// (blends 5 and 6, not drawn yet); for `item_parts`, a held item's own model, none: its mesh, moving parts and all,
// is the character's (assets::ExtraItemModel::bones), the effect its particles and ribbons.
MeshPlan mesh_plan(const M2Model& m, const assets::M2Skin* s, bool item_parts) {
    MeshPlan plan;
    plan.names.reserve(m.textures.size());
    for (const assets::M2Texture& t : m.textures) plan.names.push_back(lower(t.file));
    if (!s || item_parts) return plan;
    plan.batches.assign(s->batches.size(), 0);
    std::vector<std::uint8_t> used(m.vertices.size(), 0);
    for (std::size_t i = 0; i < s->batches.size(); ++i) {
        const assets::M2Skin::Batch& b = s->batches[i];
        if (b.texture_count == 0 || b.texture_combo >= m.texture_lookup.size() || b.section >= s->sections.size())
            continue;
        const std::uint16_t texture = m.texture_lookup[b.texture_combo];
        if (texture >= m.textures.size() || m.textures[texture].file.empty()) continue;
        const std::uint16_t blend = b.material < m.materials.size() ? m.materials[b.material].blend : 0;
        if (blend >= 5) continue;
        plan.batches[i] = 1;
        const auto& section = s->sections[b.section];
        const std::size_t end =
            std::min<std::size_t>(std::size_t{section.first_index} + section.index_count, s->indices.size());
        for (std::size_t k = section.first_index; k < end; ++k)
            if (const std::uint16_t local = s->indices[k]; local < s->vertices.size())
                if (const std::uint16_t v = s->vertices[local]; v < used.size()) used[v] = 1;
    }
    for (std::size_t v = 0; v < used.size(); ++v)
        if (used[v]) plan.vertices.push_back(static_cast<std::uint32_t>(v));
    return plan;
}

// A model an emitter draws its particles as (M2ParticleEmitter::geometry_model), read as a stage's models are.
struct ParticleModel {
    std::shared_ptr<const M2Model> model;       // null: none, or it does not read
    std::shared_ptr<const assets::M2Skin> skin; // null: nothing to draw
    MeshPlan plan;
    // A model none of whose bones moves (assets::m2_still): its plan's vertices posed once, by model vertex, the same
    // at any time and from any view. Empty: posed for each particle.
    std::vector<glm::vec3> still;
};
ParticleModel particle_model_of(std::string_view name);

// The batches of `m` (its skin `s`) that `plan` draws, its vertices posed into the world as `posed` (by model vertex;
// the plan's alone are read), as triangles: each batch's texture (its first), blend, colour and alpha (m2_batch_color,
// times `tint`) and texture coordinates (m2_batch_uv_transform) at `in_sequence` ms into `sequence`.
void batch_layers(const M2Model& m, const assets::M2Skin& s, const MeshPlan& plan, const std::vector<glm::vec3>& posed,
                  std::size_t sequence, std::uint32_t in_sequence, std::uint32_t time, const glm::vec4& tint,
                  std::vector<EffectLayer>& out) {
    for (std::size_t n = 0; n < s.batches.size(); ++n) {
        if (n >= plan.batches.size() || !plan.batches[n]) continue;
        const assets::M2Skin::Batch& b = s.batches[n];
        const std::uint16_t texture = m.texture_lookup[b.texture_combo];
        const std::uint16_t blend = b.material < m.materials.size() ? m.materials[b.material].blend : 0;
        const glm::vec4 color = assets::m2_batch_color(m, b, sequence, in_sequence, time) * tint;
        if (color.a < 0.0001f) continue; // CM2Model draws nothing below this alpha
        const glm::mat3 uv_transform = assets::m2_batch_uv_transform(m, b, sequence, in_sequence, time);
        const std::size_t uv_set = assets::m2_batch_uv_set(m, b);
        const std::string& name = plan.names[texture];
        const bool additive = blend == 3 || blend == 4;
        // The texture's wrap flags (0x1 across, 0x2 up and down): a scrolled one repeats.
        const auto wrap = static_cast<std::uint8_t>(m.textures[texture].flags & 0x3);
        EffectLayer* layer = nullptr;
        for (EffectLayer& l : out)
            if (!l.triangles.empty() && l.texture == name && l.additive == additive && l.wrap == wrap) layer = &l;
        if (!layer) {
            layer = &out.emplace_back();
            layer->texture = name;
            layer->additive = additive;
            layer->wrap = wrap;
        }
        const auto& section = s.sections[b.section];
        const std::size_t end =
            std::min<std::size_t>(std::size_t{section.first_index} + section.index_count, s.indices.size());
        for (std::size_t i = section.first_index; i + 2 < end; i += 3) {
            EffectVertex corner[3];
            bool fits = true;
            for (std::size_t c = 0; c < 3 && fits; ++c) {
                const std::uint16_t local = s.indices[i + c];
                fits = local < s.vertices.size() && s.vertices[local] < posed.size();
                if (!fits) break;
                const std::uint16_t v = s.vertices[local];
                corner[c].position = posed[v];
                corner[c].uv = glm::vec2(uv_transform * glm::vec3(m.vertices[v].uv[uv_set], 1.0f));
                corner[c].color = color;
            }
            if (fits) layer->triangles.insert(layer->triangles.end(), corner, corner + 3);
        }
    }
}

class M2EffectRun final : public EffectRun {
public:
    M2EffectRun(std::shared_ptr<const M2Model> model, std::shared_ptr<const assets::M2Skin> skin, float scale,
                float seconds, bool item_parts, std::size_t sequence, bool spawn_bones = false)
        : model_(std::move(model)), skin_(std::move(skin)), scale_(scale > 0.0f ? scale : 1.0f),
          sequence_(sequence < model_->sequences.size() ? sequence : 0),
          plan_(mesh_plan(*model_, skin_.get(), item_parts)), model_scale_(scale_), spawn_bones_(spawn_bones) {
        // The bones its emitters and ribbons hang from: the only ones a spawn's pose is asked for.
        if (spawn_bones_) {
            std::set<int> bones;
            for (const assets::M2ParticleEmitter& e : model_->particle_emitters) bones.insert(e.bone);
            for (const assets::M2Ribbon& r : model_->ribbons) bones.insert(static_cast<int>(r.bone));
            for (const int b : bones)
                if (b >= 0 && static_cast<std::size_t>(b) < model_->bones.size()) hung_from_.push_back(b);
            pose_.assign(model_->bones.size(), glm::mat4(1.0f));
        }
        const std::uint32_t length = model_->sequences.empty() ? 0 : model_->sequences[sequence_].duration;
        seconds_ = seconds < 0.0f   ? std::numeric_limits<double>::infinity()
                   : seconds > 0.0f ? seconds
                                    : std::max(1.0, static_cast<double>(length) / 1000.0);
        runs_.reserve(model_->particle_emitters.size());
        particle_models_.resize(model_->particle_emitters.size());
        for (std::size_t i = 0; i < model_->particle_emitters.size(); ++i) {
            runs_.emplace_back(*model_, i, static_cast<std::uint32_t>(i * 2654435761u + 1));
            if (const std::string& name = model_->particle_emitters[i].geometry_model; !name.empty())
                particle_models_[i] = particle_model_of(name);
        }
        ribbons_.reserve(model_->ribbons.size());
        for (std::size_t i = 0; i < model_->ribbons.size(); ++i) ribbons_.emplace_back(*model_, i);
    }

    bool update(float dt, const glm::mat4& world) override {
        if (spawn_bones_) return update_on_spawn(dt);
        if (dt <= 0.0f) return true;
        age_ += dt;
        // The clock in ms wraps past 32 bits (49 days), as the client's does.
        const auto t = static_cast<std::uint32_t>(std::fmod(age_ * 1000.0, 4294967296.0));
        const std::uint32_t length = model_->sequences.empty() ? 0 : model_->sequences[sequence_].duration;
        const std::uint32_t in_sequence = length ? t % length : 0;
        const glm::mat4 placed = world * glm::scale(glm::mat4(1.0f), glm::vec3(scale_));
        // Its billboard bones face the camera (glow sprites, flames' cards).
        std::optional<glm::mat3> facing;
        if (view_) facing = assets::m2_camera_frame(*view_, placed);
        assets::m2_pose(*model_, sequence_, in_sequence, t, facing ? &*facing : nullptr, pose_);
        const std::vector<glm::mat4>& pose = pose_;
        time_ = t;
        in_sequence_ = in_sequence;
        // Its mesh's drawn vertices, posed into the world while it emits (CM2Model's skinning).
        mesh_posed_ = skin_ && age_ < seconds_ && !plan_.vertices.empty();
        if (mesh_posed_) {
            posed_.resize(model_->vertices.size());
            for (const std::uint32_t v : plan_.vertices)
                posed_[v] = glm::vec3(placed * glm::vec4(assets::m2_skin_position(model_->vertices[v], pose), 1.0f));
        }
        bool live = false;
        for (auto& run : runs_) {
            run.set_emitting(age_ < seconds_);
            run.update(dt, sequence_, in_sequence, t, placed * assets::m2_emitter_matrix(run.emitter(), pose));
            live = live || !run.particles().empty();
        }
        for (auto& ribbon : ribbons_) {
            ribbon.set_emitting(age_ < seconds_);
            ribbon.update(dt, sequence_, in_sequence, t, placed * assets::m2_ribbon_matrix(ribbon.ribbon(), pose));
            live = live || !ribbon.strip().empty();
        }
        // Done once it no longer emits and its last particle is gone (or long after, whatever lives on).
        return age_ < seconds_ || (live && age_ < seconds_ + 30.0);
    }

    void set_view(const glm::mat4& view) override { view_ = view; }
    void finish() override { seconds_ = std::min(seconds_, age_); }
    void set_spawn_pose(const SpawnBone& bone, std::size_t sequence, std::uint32_t time,
                        const assets::SequenceBlend* from, float scale) override {
        spawn_bone_ = &bone;
        spawn_sequence_ = sequence < model_->sequences.size() ? sequence : 0;
        spawn_time_ = time;
        spawn_from_.reset();
        if (from && from->weight > 0.0f && from->sequence < model_->sequences.size()) spawn_from_ = *from;
        spawn_scale_ = scale > 0.0f && std::isfinite(scale) ? scale : 1.0f;
    }

    void layers(std::vector<EffectLayer>& out) const override {
        mesh_layers(out);
        ribbon_layers(out);
        // The layer's index in `out` (not a reference: adding another moves them).
        auto layer_for = [&](const std::string& texture, glm::uvec2 grid, bool additive, bool streak) {
            for (std::size_t i = 0; i < out.size(); ++i) {
                const EffectLayer& l = out[i];
                if (l.triangles.empty() && l.texture == texture && l.grid == grid && l.additive == additive &&
                    l.streak == streak)
                    return i;
            }
            EffectLayer& l = out.emplace_back();
            l.texture = texture;
            l.grid = grid;
            l.additive = additive;
            l.streak = streak;
            return out.size() - 1;
        };
        constexpr std::size_t kNone = static_cast<std::size_t>(-1);
        for (std::size_t r = 0; r < runs_.size(); ++r) {
            const assets::M2EmitterRun& run = runs_[r];
            const assets::M2ParticleEmitter& e = run.emitter();
            // An emitter that names a model draws its particles as that model, not as quads (CParticleEmitter2's
            // m_hasModel); one whose model does not read, nothing.
            if (!e.geometry_model.empty()) {
                model_particle_layers(run, particle_models_[r], out);
                continue;
            }
            if (run.particles().empty() || e.blend >= 5) continue; // modulating blends: not drawn yet
            if (e.texture >= model_->textures.size() || model_->textures[e.texture].file.empty()) continue;
            const bool head = (e.flags & Flags::kHead) != 0, tail = (e.flags & Flags::kTail) != 0;
            if (!head && !tail) continue; // the client draws neither (SetParticleStyle @0x00978D00)
            const std::string& texture = plan_.names[e.texture];
            const glm::uvec2 grid(std::max<std::uint16_t>(e.cols, 1), std::max<std::uint16_t>(e.rows, 1));
            const bool additive = e.blend == 3 || e.blend == 4;
            // Sizes are the model's units, as the effect's places: scaled with it (already, with flag 0x20).
            const float size_scale = (e.flags & Flags::kScaleWithModel) ? 1.0f : scale_;
            const std::size_t heads = head ? layer_for(texture, grid, additive, false) : kNone;
            const std::size_t tails = tail ? layer_for(texture, grid, additive, true) : kNone;
            for (const assets::M2Particle& p : run.particles()) {
                const auto look = run.look(p);
                if (!look) continue;
                if (heads != kNone) {
                    EffectQuad q;
                    q.position = look->position;
                    q.size = look->half_size * (2.0f * size_scale);
                    q.color = look->color;
                    q.cell = look->head_cell;
                    q.spin = look->spin;
                    out[heads].quads.push_back(q);
                }
                if (tails != kNone) {
                    // Back along its velocity for the tail's length (BuildVertex @0x0097BE80).
                    const glm::vec3 along = -look->velocity * look->tail_length;
                    // A tail under 1/36 of the model's unit long is drawn as a quad facing the camera, its size the
                    // particle's, with the tail's cell (the client measures it across the screen; here its whole
                    // length).
                    if (glm::length(along) < scale_ / 36.0f) {
                        EffectQuad q;
                        q.position = look->position;
                        q.size = look->half_size * (2.0f * size_scale);
                        q.color = look->color;
                        q.cell = look->tail_cell;
                        out[layer_for(texture, grid, additive, false)].quads.push_back(q);
                        continue;
                    }
                    EffectQuad q;
                    q.position = look->position + along * 0.5f;
                    q.along = along;
                    q.size = glm::vec2(look->half_size.x * 2.0f * size_scale, glm::length(along));
                    q.color = look->color;
                    q.cell = look->tail_cell;
                    out[tails].quads.push_back(q);
                }
            }
        }
        std::erase_if(out, [](const EffectLayer& l) { return l.quads.empty() && l.triangles.empty(); });
    }

private:
    // A spawn's own model's emitters and ribbons (spawn_bones_): each on its bone as the spawn is drawn (the converted
    // model's bone i is the M2's, its units `model_scale_` times the M2's), its tracks at the spawn's clip's place in
    // the M2 sequence it was made of. Runs for ever; a frame without the spawn's pose shows what it made, aging.
    bool update_on_spawn(float dt) {
        const SpawnBone* bone = std::exchange(spawn_bone_, nullptr);
        if (dt <= 0.0f) return true;
        age_ += dt;
        const auto t = static_cast<std::uint32_t>(std::fmod(age_ * 1000.0, 4294967296.0));
        time_ = t;
        sequence_ = spawn_sequence_;
        in_sequence_ = spawn_time_;
        // Sizes and speeds: the spawn's scale over the conversion's (as an effect's scale_).
        scale_ = model_scale_ * spawn_scale_;
        bool placed = bone != nullptr;
        // The M2 bone's matrix in the world: the converted bone's (its rest at the M2's times model_scale_) after
        // scaling the M2's units up to it.
        const glm::mat4 to_converted = glm::scale(glm::mat4(1.0f), glm::vec3(model_scale_));
        for (const int b : hung_from_) {
            glm::mat4 world(1.0f);
            if (placed && (*bone)(b, world)) pose_[static_cast<std::size_t>(b)] = world * to_converted;
            else placed = false;
        }
        // Not placed: nothing more is emitted (from last frame's places), and what was lives on.
        for (auto& run : runs_) {
            run.set_emitting(placed);
            run.update(dt, sequence_, in_sequence_, t, assets::m2_emitter_matrix(run.emitter(), pose_),
                       spawn_from_ ? &*spawn_from_ : nullptr);
        }
        for (auto& ribbon : ribbons_) {
            ribbon.set_emitting(placed);
            ribbon.update(dt, sequence_, in_sequence_, t, assets::m2_ribbon_matrix(ribbon.ribbon(), pose_),
                          spawn_from_ ? &*spawn_from_ : nullptr);
        }
        return true;
    }

    // The ribbons as triangles, two an edge to the next (the client's strip, CRibbonEmitter::Render @0x00980B70),
    // drawn once for each of its textures with its material's blend; a texture that is not a file, or a modulating
    // blend (5 and 6, not drawn yet), is left out. Each triangle takes the colour of the older edge it starts at (the
    // client blends the two edges' colours across it).
    void ribbon_layers(std::vector<EffectLayer>& out) const {
        const M2Model& m = *model_;
        for (const assets::M2RibbonRun& run : ribbons_) {
            const std::vector<assets::M2RibbonEdge> strip = run.strip();
            if (strip.size() < 2) continue;
            const assets::M2Ribbon& r = run.ribbon();
            for (std::size_t j = 0; j < r.textures.size(); ++j) {
                const std::uint16_t texture = r.textures[j];
                if (texture >= m.textures.size() || m.textures[texture].type != 0 || m.textures[texture].file.empty())
                    continue;
                const std::uint16_t material = j < r.materials.size() ? r.materials[j] : 0;
                const std::uint16_t blend = material < m.materials.size() ? m.materials[material].blend : 0;
                if (blend >= 5) continue;
                const std::string& name = plan_.names[texture];
                const bool additive = blend == 3 || blend == 4;
                EffectLayer* layer = nullptr;
                for (EffectLayer& l : out)
                    if (!l.triangles.empty() && l.texture == name && l.additive == additive && l.wrap == 0) layer = &l;
                if (!layer) {
                    layer = &out.emplace_back();
                    layer->texture = name;
                    layer->additive = additive;
                }
                // u from the cell's start at the point on over the edge lifetime; v across, below to above.
                const float per_second = run.u_span() / run.edge_lifetime();
                auto corner = [&](const assets::M2RibbonEdge& e, bool above, const glm::vec4& color) {
                    EffectVertex v;
                    v.position = above ? e.above : e.below;
                    v.uv = glm::vec2(run.u0() + e.age * per_second, run.v0() + (above ? run.v_span() : 0.0f));
                    v.color = color;
                    return v;
                };
                for (std::size_t i = 0; i + 1 < strip.size(); ++i) {
                    const assets::M2RibbonEdge& a = strip[i];
                    const assets::M2RibbonEdge& b = strip[i + 1];
                    if (a.color.a < 0.0001f) continue;
                    const EffectVertex quad[6] = {corner(a, false, a.color), corner(a, true, a.color),
                                                  corner(b, false, a.color), corner(a, true, a.color),
                                                  corner(b, true, a.color),  corner(b, false, a.color)};
                    layer->triangles.insert(layer->triangles.end(), quad, quad + 6);
                }
            }
        }
    }

    // The model's own mesh as it stands now.
    void mesh_layers(std::vector<EffectLayer>& out) const {
        if (!mesh_posed_) return;
        batch_layers(*model_, *skin_, plan_, posed_, sequence_, in_sequence_, time_, glm::vec4(1.0f), out);
    }

    // `run`'s particles each drawn as its model `pm` (CParticleEmitter2::RenderParticle @0x0097A670): placed, turned
    // and sized as model_look says, tinted by the particle's colour and alpha, playing its first sequence from the
    // particle's birth. The model's own emitters and ribbons are not run. At most kMostModelParticles of an emitter,
    // the oldest first: each is posed on its own, unless the model's bones never move (ParticleModel::still).
    void model_particle_layers(const assets::M2EmitterRun& run, const ParticleModel& pm,
                               std::vector<EffectLayer>& out) const {
        if (!pm.model || !pm.skin || pm.skin->batches.empty()) return;
        const M2Model& m = *pm.model;
        const assets::M2ParticleEmitter& e = run.emitter();
        // Sizes are the model's units, as the effect's places: scaled with it (already, with flag 0x20 or in the
        // emitter's frame).
        const bool scaled = (e.flags & (Flags::kScaleWithModel | Flags::kInEmitterFrame)) != 0;
        const glm::mat4 size = glm::scale(glm::mat4(1.0f), glm::vec3(scaled ? 1.0f : scale_));
        const std::uint32_t length = m.sequences.empty() ? 0 : m.sequences[0].duration;
        std::vector<glm::vec3>& posed = particle_posed_;
        posed.resize(m.vertices.size());
        std::size_t drawn = 0;
        for (const assets::M2Particle& p : run.particles()) {
            if (drawn == kMostModelParticles) break;
            const auto look = run.model_look(p);
            if (!look || look->color.a < 0.0001f) continue;
            ++drawn;
            const glm::mat4 placed = look->transform * size;
            const auto age = static_cast<std::uint32_t>(std::max(0.0f, p.age) * 1000.0f);
            const std::uint32_t in_sequence = length ? age % length : 0;
            if (!pm.still.empty()) {
                for (const std::uint32_t v : pm.plan.vertices)
                    posed[v] = glm::vec3(placed * glm::vec4(pm.still[v], 1.0f));
            } else {
                std::optional<glm::mat3> facing;
                if (view_) facing = assets::m2_camera_frame(*view_, placed);
                assets::m2_pose(m, 0, in_sequence, time_, facing ? &*facing : nullptr, particle_pose_);
                for (const std::uint32_t v : pm.plan.vertices)
                    posed[v] = glm::vec3(placed * glm::vec4(assets::m2_skin_position(m.vertices[v], particle_pose_),
                                                            1.0f));
            }
            batch_layers(m, *pm.skin, pm.plan, posed, 0, in_sequence, time_, look->color, out);
        }
    }

    // A whirlwind's funnel keeps some 300 live, each a model of a dozen vertices.
    static constexpr std::size_t kMostModelParticles = 1024;

    std::shared_ptr<const M2Model> model_;
    std::shared_ptr<const assets::M2Skin> skin_; // null: no mesh drawn
    std::vector<ParticleModel> particle_models_; // each emitter's (none for most)
    float scale_ = 1.0f;
    std::size_t sequence_ = 0; // the sequence it plays, over and over
    MeshPlan plan_; // for a held item's own model (item_parts), its effect batches only
    std::optional<glm::mat4> view_; // the camera's view matrix, for the billboard bones
    double seconds_ = 1.0, age_ = 0.0; // seconds_ infinite: for ever
    std::uint32_t time_ = 0, in_sequence_ = 0;
    std::vector<glm::mat4> pose_;  // its bones, this frame
    std::vector<glm::vec3> posed_; // the model's drawn vertices in the world, this frame (by model vertex)
    bool mesh_posed_ = false;      // posed_ holds this frame's: the mesh is drawn
    // Scratch for the particles drawn as models, kept from frame to frame so as not to allocate.
    mutable std::vector<glm::mat4> particle_pose_;
    mutable std::vector<glm::vec3> particle_posed_;
    std::vector<assets::M2EmitterRun> runs_;
    std::vector<assets::M2RibbonRun> ribbons_;
    // A spawn's own model's (set_spawn_pose): the conversion's scale, the bones its parts hang from, and this frame's
    // pose, kept until update.
    float model_scale_ = 1.0f;
    bool spawn_bones_ = false;
    std::vector<int> hung_from_;
    const SpawnBone* spawn_bone_ = nullptr;
    std::size_t spawn_sequence_ = 0;
    std::uint32_t spawn_time_ = 0;
    std::optional<assets::SequenceBlend> spawn_from_; // the sequence the spawn blends out of, this frame
    float spawn_scale_ = 1.0f;
};

// A look's kit on a spawn: each model at its point, turned with the spawn's heading, the stage's offset, turn and
// size over them. A point the spawn's model lacks, or one the points were not given for, is at its feet.
class M2KitRun final : public EffectRun {
public:
    struct Part {
        std::unique_ptr<EffectRun> run;
        assets::SpellPoint point = assets::SpellPoint::Base;
        glm::mat4 local{1.0f}; // the stage's offset and turn, then the model's own offset and turn
        std::optional<glm::mat4> fixed; // a world part: where it was first placed
        bool done = false;
    };
    explicit M2KitRun(std::vector<Part> parts) : parts_(std::move(parts)) {}

    void set_view(const glm::mat4& view) override {
        for (Part& p : parts_) p.run->set_view(view);
    }
    void set_points(const EffectPoints& points) override { points_ = points; }
    void finish() override {
        for (Part& p : parts_) p.run->finish();
    }

    bool update(float dt, const glm::mat4& world) override {
        // The spawn's heading alone: its points give where, not which way.
        glm::mat4 heading = world;
        heading[3] = glm::vec4(0, 0, 0, 1);
        const glm::vec3 feet(world[3]);
        bool live = false;
        for (Part& p : parts_) {
            if (p.done) continue;
            glm::vec3 at = feet;
            if (const int n = eq_point(p.point); n >= 0 && points_[static_cast<std::size_t>(n)])
                at = *points_[static_cast<std::size_t>(n)];
            glm::mat4 placed = glm::translate(glm::mat4(1.0f), at) * heading * p.local;
            if (p.point == assets::SpellPoint::World) {
                if (!p.fixed) p.fixed = placed;
                placed = *p.fixed;
            }
            p.done = !p.run->update(dt, placed);
            live = live || !p.done;
        }
        return live;
    }

    void layers(std::vector<EffectLayer>& out) const override {
        for (const Part& p : parts_)
            if (!p.done) p.run->layers(out);
    }

    // The EQ spell point a look's point stands at (kSpellPointNames' order), or -1 for the feet. EQ's models have
    // no weapon or special points: a weapon is at its hand, a special one at the chest (docs/unknowns.md).
    static int eq_point(assets::SpellPoint p) {
        using P = assets::SpellPoint;
        switch (p) {
        case P::Head: return 2;
        case P::Chest: case P::Special1: case P::Special2: case P::Special3: return 1;
        case P::LeftHand: case P::LeftWeapon: return 3;
        case P::RightHand: case P::RightWeapon: return 4;
        case P::Breath: return 9;
        default: return -1;
        }
    }

private:
    std::vector<Part> parts_;
    EffectPoints points_{};
};

// The pack's m2/ folder, its spell_visuals.txt and eqspell_overrides.txt, the archive folder's spell tables, and
// the models read: made again each time the pack is set.
struct Index {
    std::uint64_t generation = 0;
    std::optional<std::filesystem::path> folder;
    std::map<std::int32_t, assets::SpellVisualLook> visuals;
    assets::SpellOverrides overrides;
    // Blocks tried in game (/debug_m2_spell_change, m2_try_spell_block): each in place of the file's block of its
    // kind and number, until the zone changes or the pack is set again.
    assets::SpellOverrides tried;
    struct Loaded {
        std::shared_ptr<const M2Model> model; // null: it does not read
        std::shared_ptr<const assets::M2Skin> skin; // null: none (its particles alone are drawn)
    };
    std::map<std::string, Loaded> models; // by lower-case name and sequence
    // Read when a look first needs them; Spell.dbc (large) only for a spelldbc.
    std::shared_ptr<const assets::SpellDbcTables> tables, spell_tables;
    std::set<std::string> warned; // each missing look is logged once
    std::map<std::string, std::shared_ptr<const std::vector<std::byte>>> sounds; // by lower-case name; null: missing
};

std::mutex index_mutex;
assets::PackKept<Index> index_kept;

std::string_view as_text(const std::vector<std::byte>& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

std::shared_ptr<Index> index() {
    const std::uint64_t generation = assets::texture_overrides().generation();
    std::lock_guard lock(index_mutex);
    if (auto kept = index_kept.find(generation)) return kept;
    auto index = std::make_shared<Index>();
    index->generation = generation;
    const std::filesystem::path pack = assets::texture_overrides().folder();
    if (!pack.empty()) {
        index->folder = folder_in(pack, "m2");
        // The folder of before: no longer read.
        if (folder_in(pack, "effects"))
            log::warn("the texture pack's effects/ folder is not read; M2 spell effects are in its m2/ folder "
                      "(docs/m2-models.md \"Spell effects\")");
    }
    if (index->folder) {
        if (file_in(*index->folder, "spells.txt"))
            log::warn("m2/spells.txt is no longer read: give spells their looks in m2/eqspell_overrides.txt "
                      "(docs/m2-models.md \"Spell effects\"; m2spells writes a starting one)");
        if (auto file = file_in(*index->folder, "spell_visuals.txt")) {
            if (const auto bytes = read_file(*file)) {
                std::vector<std::string> problems;
                index->visuals = assets::parse_spell_visuals(as_text(*bytes), &problems);
                for (const auto& p : problems) log::warn("m2/spell_visuals.txt: {}", p);
            } else {
                log::warn("m2/spell_visuals.txt cannot be read");
            }
        }
        if (auto file = file_in(*index->folder, "eqspell_overrides.txt")) {
            if (const auto bytes = read_file(*file)) {
                std::vector<std::string> problems;
                index->overrides = assets::parse_eqspell_overrides(as_text(*bytes), &problems);
                for (const auto& p : problems) log::warn("m2/eqspell_overrides.txt: {}", p);
            } else {
                log::warn("m2/eqspell_overrides.txt cannot be read");
            }
        }
        log::info("m2/: {} spells and {} effects in eqspell_overrides.txt, {} looks in spell_visuals.txt",
                  index->overrides.spells.size(), index->overrides.effects.size(), index->visuals.size());
    }
    index_kept.keep(index);
    return index;
}

// Read all of a model's sequences' .anim files (model_of): a spawn's own model plays whichever its clip was made of.
constexpr std::size_t kEverySequence = std::numeric_limits<std::size_t>::max();

// The model `name` playing `sequence`, read once for the pack (with that sequence's .anim when it keeps one, every
// .anim for kEverySequence, and its skin).
Index::Loaded model_of(Index& index, const std::string& name, std::size_t sequence = 0) {
    const bool every = sequence == kEverySequence;
    const std::string key = lower(name) + "#" + (every ? std::string("all") : std::to_string(sequence));
    {
        std::lock_guard lock(index_mutex);
        if (auto it = index.models.find(key); it != index.models.end()) return it->second;
    }
    Index::Loaded out;
    const auto archives = assets::pack_archives();
    std::optional<std::vector<std::byte>> bytes;
    std::optional<std::filesystem::path> loose;
    if (archives) bytes = archives->read(name);
    if (!bytes && index.folder && (loose = file_in(*index.folder, base_name(name)))) bytes = read_file(*loose);
    std::string why = "not in the archive folder or m2/";
    if (bytes) {
        const auto skeleton = [&](std::uint32_t id) -> std::optional<std::vector<std::byte>> {
            const std::string skel = assets::file_id_name(id, "skel");
            if (archives && !loose)
                if (auto b = archives->read(skel)) return b;
            if (index.folder)
                if (auto p = file_in(*index.folder, base_name(skel))) return read_file(*p);
            return std::nullopt;
        };
        if (auto m = assets::read_m2(*bytes, &why, skeleton)) {
            auto read_anim = [&](std::size_t q) {
                const std::string anim = assets::m2_anim_name(name, m->anim_files, m->sequences[q]);
                std::optional<std::vector<std::byte>> anim_bytes;
                if (archives && !loose) anim_bytes = archives->read(anim);
                if (!anim_bytes && index.folder)
                    if (auto p = file_in(*index.folder, base_name(anim))) anim_bytes = read_file(*p);
                if (anim_bytes) assets::read_m2_anim(*m, q, *anim_bytes);
            };
            if (every) {
                for (std::size_t q = 0; q < m->sequences.size(); ++q)
                    if (!m->sequences[q].alias() && !m->sequences[q].in_model()) read_anim(q);
                sequence = 0;
            }
            if (sequence >= m->sequences.size()) {
                log::warn("M2 effect {}: it has {} sequences, not {}; it plays its first", name, m->sequences.size(),
                          sequence + 1);
                sequence = 0;
            }
            if (!every && !m->sequences.empty() && !m->sequences[sequence].in_model()) read_anim(sequence);
            if (!m->particle_error.empty()) log::warn("M2 effect {}: its emitters: {}", name, m->particle_error);
            std::optional<std::vector<std::byte>> skin_bytes;
            for (const std::string& skin_name : assets::m2_skin_names(name, *bytes)) {
                if (archives && !loose) skin_bytes = archives->read(skin_name);
                if (!skin_bytes && index.folder)
                    if (auto p = file_in(*index.folder, base_name(skin_name))) skin_bytes = read_file(*p);
                if (skin_bytes) break;
            }
            std::string skin_why = "no skin file";
            if (skin_bytes)
                if (auto s = assets::read_m2_skin(*skin_bytes, &skin_why)) {
                    out.skin = std::make_shared<const assets::M2Skin>(std::move(*s));
                    skin_why.clear();
                }
            if (!skin_why.empty()) log::info("M2 effect {}: its mesh is not drawn: {}", name, skin_why);
            out.model = std::make_shared<const M2Model>(std::move(*m));
            log::info("M2 effect {}: {} emitters, {} ribbons, {} batches", name, out.model->particle_emitters.size(),
                      out.model->ribbons.size(), out.skin ? out.skin->batches.size() : 0);
        }
    }
    if (!out.model) log::warn("M2 effect {}: {}", name, why);
    std::lock_guard lock(index_mutex);
    index.models.emplace(key, out);
    return out;
}

ParticleModel particle_model_of(std::string_view name) {
    // Named .mdx in the files, read as the .m2 (as the client's model cache reads it).
    const Index::Loaded loaded = model_of(*index(), assets::m2_file_name(name));
    ParticleModel out{loaded.model, loaded.skin, {}, {}};
    if (!out.model) return out;
    out.plan = mesh_plan(*out.model, out.skin.get(), false);
    if (out.skin && assets::m2_still(*out.model)) {
        const auto pose = assets::m2_pose(*out.model, 0, 0);
        out.still.resize(out.model->vertices.size());
        for (const std::uint32_t v : out.plan.vertices)
            out.still[v] = assets::m2_skin_position(out.model->vertices[v], pose);
    }
    return out;
}

// Logs `what` once for the pack.
void warn_once(Index& index, const std::string& what) {
    {
        std::lock_guard lock(index_mutex);
        if (!index.warned.insert(what).second) return;
    }
    log::warn("{}", what);
}

// The archive folder's spell tables (with Spell.dbc when `spells`), read once for the pack; null without archives.
std::shared_ptr<const assets::SpellDbcTables> tables_of(Index& index, bool spells) {
    {
        std::lock_guard lock(index_mutex);
        if (const auto& t = spells ? index.spell_tables : index.tables) return t;
    }
    const auto archives = assets::pack_archives();
    if (!archives) {
        warn_once(index, "M2 spell looks: the archive folder (the pack's m2/assets.txt) is not named or does not open");
        return nullptr;
    }
    std::vector<std::string> problems;
    auto t = std::make_shared<const assets::SpellDbcTables>(assets::SpellDbcTables::read(*archives, spells, &problems));
    for (const auto& p : problems) log::warn("M2 spell looks: {}", p);
    std::lock_guard lock(index_mutex);
    (spells ? index.spell_tables : index.tables) = t;
    return t;
}

// Look `number`: spell_visuals.txt's block, else (below kFirstPackSpellNumber) the archive folder's row. Why not,
// into `notes` when given.
std::optional<assets::SpellVisualLook> look_of(Index& index, std::int32_t number, const std::string& who,
                                               std::vector<std::string>* notes = nullptr) {
    if (const auto it = index.visuals.find(number); it != index.visuals.end()) return it->second;
    if (number < assets::kFirstPackSpellNumber)
        if (const auto tables = tables_of(index, false))
            if (auto look = tables->visual(number)) return look;
    const std::string why = who + ": spell_visual " + std::to_string(number) +
                            " is neither in m2/spell_visuals.txt nor a SpellVisual.dbc row of the archive folder";
    warn_once(index, why);
    if (notes) notes->push_back(why);
    return std::nullopt;
}

// The stage of the request: 0 cast, 1 impact, 2 missile.
std::size_t stage_of(const SpellStageRequest& request) {
    switch (request.stage) {
    case EffectStage::Impact: return 1;
    case EffectStage::Missile: return 2;
    case EffectStage::State: return 3;
    default: return 0;
    }
}

// What eqspell_overrides.txt gives a stage: its [spell] block's, else its [effect] block's (a block tried in game in
// place of the file's of its kind and number), and (a spell_visual or spelldbc) the look. Nullopt when neither gives
// it, or its look cannot be found (logged once). `notes` (when given): why its look was not found, and what of the
// block's changes to its look did not take.
struct StageLook {
    const assets::SpellStageOverride* s = nullptr;
    const assets::SpellOverride* block = nullptr; // the block that gives the stage
    std::optional<assets::SpellVisualLook> look;
    std::string who;
    std::int32_t look_number = 0; // the look's, a spell_visual's or the spelldbc row's
};
std::optional<StageLook> stage_look(Index& idx, const SpellStageRequest& request, std::size_t stage,
                                    std::vector<std::string>* notes = nullptr) {
    StageLook out;
    auto take = [&](const std::map<std::int32_t, assets::SpellOverride>& tried,
                    const std::map<std::int32_t, assets::SpellOverride>& blocks, std::uint32_t number,
                    const char* kind) {
        if (out.s || number == 0 || number > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()))
            return;
        const auto key = static_cast<std::int32_t>(number);
        const assets::SpellOverride* block = nullptr;
        bool is_tried = false;
        if (const auto it = tried.find(key); it != tried.end()) {
            block = &it->second;
            is_tried = true;
        } else if (const auto at = blocks.find(key); at != blocks.end()) {
            block = &at->second;
        }
        if (!block || block->stages[stage].source == assets::SpellStageSource::NotGiven) return;
        out.s = &block->stages[stage];
        out.block = block;
        out.who = std::string(is_tried ? "/debug_m2_spell_change [" : "m2/eqspell_overrides.txt [") + kind + " " +
                  std::to_string(number) + "]";
    };
    take(idx.tried.spells, idx.overrides.spells, request.spell, "spell");
    take(idx.tried.effects, idx.overrides.effects, request.effect, "effect");
    if (!out.s) return std::nullopt;
    const auto source = out.s->source;
    if (source != assets::SpellStageSource::SpellVisual && source != assets::SpellStageSource::SpellDbc) return out;
    std::int32_t number = out.s->number;
    if (source == assets::SpellStageSource::SpellDbc) {
        const auto tables = out.s->number < assets::kFirstPackSpellNumber ? tables_of(idx, true) : nullptr;
        number = tables ? tables->visual_of_spell(out.s->number) : 0;
        if (number <= 0) {
            const std::string why = out.who + ": spelldbc " + std::to_string(out.s->number) +
                                    " is not a Spell.dbc row of the archive folder with a look";
            warn_once(idx, why);
            if (notes) notes->push_back(why);
            return std::nullopt;
        }
    }
    out.look_number = number;
    out.look = look_of(idx, number, out.who, notes);
    if (!out.look) return std::nullopt;
    // The block's changes to the look's models, for this spell (or effect) alone.
    if (!out.block->look_keys.empty()) {
        std::vector<std::string> problems;
        out.look = assets::apply_spell_look_keys(std::move(*out.look), out.block->look_keys, &problems);
        for (const std::string& p : problems) {
            const std::string what = out.who + " over spell_visual " + std::to_string(number) + ": " + p;
            warn_once(idx, what);
            if (notes) notes->push_back(what);
        }
    }
    return out;
}

// The kit the struck spawn's impact plays (Spell_C_GetAppropriateImpactKit): its own, else the impact kit.
assets::SpellKit target_impact_kit(const assets::SpellVisualLook& look) {
    return look.kit(assets::SpellKit::TargetImpact).empty() ? assets::SpellKit::Impact : assets::SpellKit::TargetImpact;
}

// Sound file `name`'s bytes, read once for the pack: the archive folder, else a file of that name in m2/.
std::shared_ptr<const std::vector<std::byte>> sound_of(Index& index, const std::string& name) {
    const std::string key = lower(name);
    {
        std::lock_guard lock(index_mutex);
        if (auto it = index.sounds.find(key); it != index.sounds.end()) return it->second;
    }
    std::optional<std::vector<std::byte>> bytes;
    if (const auto archives = assets::pack_archives()) bytes = archives->read(name);
    if (!bytes && index.folder)
        if (auto p = file_in(*index.folder, base_name(name))) bytes = read_file(*p);
    std::shared_ptr<const std::vector<std::byte>> out;
    if (bytes) out = std::make_shared<const std::vector<std::byte>>(std::move(*bytes));
    else log::warn("M2 spell sound {}: not in the archive folder or m2/", name);
    std::lock_guard lock(index_mutex);
    index.sounds.emplace(key, out);
    return out;
}

} // namespace

std::unique_ptr<EffectRun> make_m2_effect(std::shared_ptr<const assets::M2Model> model,
                                          std::shared_ptr<const assets::M2Skin> skin, float scale, float seconds,
                                          bool item_parts, std::size_t sequence) {
    const bool runs = !model || !model->particle_emitters.empty() || !model->ribbons.empty();
    if (!model || (!runs && (!skin || skin->batches.empty()))) return nullptr;
    return std::make_unique<M2EffectRun>(std::move(model), std::move(skin), scale, seconds, item_parts, sequence);
}

namespace {

// Moved by `offset` (forward, left, up), turned `turn` degrees to the left about up, then its front tipped up `pitch`
// degrees about its left axis (assets::SpellModel::pitch): about y, the other way, as x (forward) to z (up) is.
glm::mat4 placing(const glm::vec3& offset, float turn, float pitch) {
    const glm::mat4 turned = glm::rotate(glm::translate(glm::mat4(1.0f), offset), glm::radians(turn),
                                         glm::vec3(0, 0, 1));
    return glm::rotate(turned, glm::radians(-pitch), glm::vec3(0, 1, 0));
}

} // namespace

bool m2_spell_effect(const SpellStageRequest& request, std::vector<StageEffect>& out, bool& replaces) {
    const auto idx = index();
    const std::size_t stage = stage_of(request);
    const auto sl = stage_look(*idx, request, stage);
    if (!sl) return false;
    const assets::SpellStageOverride* s = sl->s;
    if (s->source == assets::SpellStageSource::None) {
        replaces = true;
        return true;
    }
    // The models the stage plays, and on whom.
    struct Want {
        assets::SpellModel model;
        bool on_caster = false;
    };
    std::vector<Want> wants;
    if (s->source == assets::SpellStageSource::M2Model) {
        assets::SpellModel m;
        m.m2model = s->m2model;
        wants.push_back({std::move(m), false});
    } else {
        const assets::SpellVisualLook& look = *sl->look;
        using K = assets::SpellKit;
        auto add = [&](K kit, bool on_caster) {
            for (const assets::SpellModel& m : look.kit(kit).models) wants.push_back({m, on_caster});
        };
        if (stage == 0) {
            add(K::Precast, true);
        } else if (stage == 2) {
            add(K::Missile, false);
        } else if (stage == 3) {
            add(K::State, false);
        } else {
            // The target's own kit, else the impact kit; the caster's, as it lands.
            add(target_impact_kit(look), false);
            add(K::Cast, true);
            add(K::CasterImpact, true);
        }
        // A look with nothing to show at this stage (a sound alone, or no missile): the game's own plays.
        if (wants.empty()) return false;
    }
    const glm::mat4 stage_frame = placing(s->offset, s->turn, s->pitch);
    // The pack's spell_scale (kM2SpellToEqScale, 10 when not given): the look's models, and their places from their
    // points, in EQ's size; the stage's own offset is EQ's units already.
    const float size = assets::pack_spell_scale() * s->scale;
    std::array<std::vector<M2KitRun::Part>, 2> parts; // the target's, the caster's
    for (const Want& w : wants) {
        const Index::Loaded loaded = model_of(*idx, assets::m2_file_name(w.model.m2model), s->sequence);
        // A missile's plays until it lands, a state's until its buff goes (finish()).
        const float seconds = stage >= 2 ? -1.0f : s->seconds;
        auto run = make_m2_effect(loaded.model, loaded.skin, w.model.scale * size, seconds, false, s->sequence);
        if (!run) continue;
        M2KitRun::Part p;
        p.run = std::move(run);
        p.point = w.model.point;
        p.local = stage_frame * placing(w.model.offset * size, w.model.turn, w.model.pitch);
        parts[w.on_caster ? 1 : 0].push_back(std::move(p));
    }
    // Nothing of it reads (each model's problem logged): the game's emitters play.
    if (parts[0].empty() && parts[1].empty()) return false;
    for (std::size_t i = 0; i < 2; ++i)
        if (!parts[i].empty()) out.push_back({std::make_unique<M2KitRun>(std::move(parts[i])), i == 1});
    replaces = !s->keepeq;
    return true;
}

bool m2_spell_sound(const SpellStageRequest& request, std::vector<StageSound>& out, bool& replaces) {
    const std::size_t stage = stage_of(request);
    if (stage == 3) return false; // a state kit's sound: not played
    const auto idx = index();
    const auto sl = stage_look(*idx, request, stage);
    if (!sl) return false;
    const assets::SpellStageOverride* s = sl->s;
    if (s->source == assets::SpellStageSource::None) {
        replaces = true; // nothing plays for the stage: silence
        return true;
    }
    if (!sl->look) return false; // one model has no sound of its own: the game's plays
    const assets::SpellVisualLook& look = *sl->look;
    using K = assets::SpellKit;
    // One file of each kit's list, by weight, as SoundEntries' are picked.
    static std::mutex roll_mutex;
    static std::minstd_rand roll(0x5eedu);
    auto add = [&](K kit, bool on_caster) {
        std::uint32_t r = 0;
        {
            std::lock_guard lock(roll_mutex);
            r = static_cast<std::uint32_t>(roll());
        }
        const assets::SpellSoundFile* f = assets::pick_spell_sound(look.kit(kit).sound, r);
        if (!f) return;
        if (auto data = sound_of(*idx, f->file)) out.push_back({f->file, std::move(data), on_caster});
    };
    if (stage == 0) {
        add(K::Precast, true);
    } else if (stage == 2) {
        add(K::Missile, false); // looped on the missile while it flies (app::SpellParticles::flying_sounds)
    } else {
        add(target_impact_kit(look), false);
        add(K::Cast, true);
        add(K::CasterImpact, true);
    }
    // A look with no sound at this stage, or none that reads: the game's plays.
    if (out.empty()) return false;
    replaces = !s->keepeq;
    return true;
}

std::unique_ptr<EffectRun> m2_model_effect(std::string_view model, float scale, bool item_parts) {
    const auto idx = index();
    const Index::Loaded loaded = model_of(*idx, assets::m2_file_name(model));
    return make_m2_effect(loaded.model, loaded.skin, scale, -1.0f, item_parts);
}

std::unique_ptr<EffectRun> make_m2_spawn_effect(std::shared_ptr<const assets::M2Model> model, float scale) {
    if (!model || (model->particle_emitters.empty() && model->ribbons.empty())) return nullptr;
    // Its mesh is the spawn's (the actor renderer's): the emitters and ribbons alone.
    return std::make_unique<M2EffectRun>(std::move(model), nullptr, scale, -1.0f, false, 0, true);
}

std::unique_ptr<EffectRun> m2_spawn_model_effect(std::string_view model, float scale) {
    const auto idx = index();
    const Index::Loaded loaded = model_of(*idx, assets::m2_file_name(model), kEverySequence);
    return make_m2_spawn_effect(loaded.model, scale);
}

std::optional<std::vector<std::byte>> m2_effect_texture(std::string_view name) {
    // Any BLP: a spell stage's model or a held item's glow may name it.
    if (!lower(name).ends_with(".blp")) return std::nullopt;
    const auto idx = index();
    if (const auto archives = assets::pack_archives())
        if (auto bytes = archives->read(name)) return bytes;
    if (idx->folder)
        if (auto path = file_in(*idx->folder, base_name(name))) return read_file(*path);
    return std::nullopt;
}

bool m2_try_spell_block(bool effect, std::int32_t number, std::string_view keys, std::string* why) {
    auto fail = [&](std::string what) {
        if (why) *why = std::move(what);
        return false;
    };
    if (number < 1) return fail("a spell or effect number is 1 or more");
    // Read as the file's block would be: its keys on the lines after its header.
    const std::string text = std::format("[{} {}]\n{}", effect ? "effect" : "spell", number, keys);
    std::vector<std::string> problems;
    assets::SpellOverrides parsed = assets::parse_eqspell_overrides(text, &problems);
    if (!problems.empty()) {
        std::string all;
        for (const std::string& p : problems) all += (all.empty() ? "" : "; ") + p;
        return fail(all);
    }
    auto& blocks = effect ? parsed.effects : parsed.spells;
    const auto it = blocks.find(number);
    if (it == blocks.end()) return fail("the block does not read");
    if (std::all_of(it->second.stages.begin(), it->second.stages.end(), [](const assets::SpellStageOverride& st) {
            return st.source == assets::SpellStageSource::NotGiven;
        }))
        return fail("it gives no stage: spell_visual, spelldbc, or a stage's casting_, landing_, flight_ or lasting_ "
                    "keys");
    const auto idx = index();
    (effect ? idx->tried.effects : idx->tried.spells).insert_or_assign(number, std::move(it->second));
    return true;
}

bool m2_untry_spell_blocks(bool effect, std::int32_t number) {
    const auto idx = index();
    if (number == 0) {
        const bool any = !idx->tried.spells.empty() || !idx->tried.effects.empty();
        idx->tried = {};
        return any;
    }
    return (effect ? idx->tried.effects : idx->tried.spells).erase(number) > 0;
}

namespace {

std::string_view stage_name(std::size_t stage) {
    static constexpr std::array<std::string_view, assets::kSpellStageCount> kNames{"casting", "landing", "flight",
                                                                                    "lasting"};
    return kNames[stage];
}

// A stage's own keys that change what it plays, as ", scale 2, keepeq ..." (none: empty).
std::string stage_keys_text(const assets::SpellStageOverride& s) {
    std::string out;
    if (s.scale != 1.0f) out += std::format(", scale {:g}", s.scale);
    if (s.seconds != 0.0f) out += std::format(", seconds {:g}", s.seconds);
    if (s.sequence != 0) out += std::format(", sequence {}", s.sequence);
    if (s.offset != glm::vec3(0.0f)) out += std::format(", offset {:g} {:g} {:g}", s.offset.x, s.offset.y, s.offset.z);
    if (s.turn != 0.0f) out += std::format(", turn {:g}", s.turn);
    if (s.pitch != 0.0f) out += std::format(", pitch {:g}", s.pitch);
    if (s.keepeq) out += ", keepeq";
    return out;
}

} // namespace

std::vector<std::string> m2_describe_spell(const SpellStageRequest& request) {
    const auto idx = index();
    std::vector<std::string> out;
    using K = assets::SpellKit;
    for (std::size_t stage = 0; stage < assets::kSpellStageCount; ++stage) {
        SpellStageRequest r = request;
        r.stage = stage == 0 ? EffectStage::Cast
                  : stage == 1 ? EffectStage::Impact
                  : stage == 2 ? EffectStage::Missile
                               : EffectStage::State;
        std::vector<std::string> notes;
        const auto sl = stage_look(*idx, r, stage, &notes);
        const std::string name(stage_name(stage));
        if (!sl) {
            out.push_back(name + (notes.empty() ? ": no block gives it: EQ's own plays"
                                                : ": its look is not found: EQ's own plays"));
            for (const std::string& n : notes) out.push_back("  " + n);
            continue;
        }
        const assets::SpellStageOverride& s = *sl->s;
        const std::string keys = stage_keys_text(s);
        if (s.source == assets::SpellStageSource::None) {
            out.push_back(name + ": none, from " + sl->who + ": nothing plays, and no sound");
            continue;
        }
        if (s.source == assets::SpellStageSource::M2Model) {
            const bool reads = model_of(*idx, assets::m2_file_name(s.m2model), s.sequence).model != nullptr;
            out.push_back(name + ": m2model " + s.m2model + keys + ", from " + sl->who +
                          (reads ? "" : " (does not read: the log says why; EQ's own plays)"));
            continue;
        }
        out.push_back(std::format("{}: {}spell_visual {}{}, from {}", name,
                                  s.source == assets::SpellStageSource::SpellDbc
                                      ? std::format("spelldbc {}'s look, ", s.number)
                                      : std::string(),
                                  sl->look_number, keys, sl->who));
        const assets::SpellVisualLook& look = *sl->look;
        std::vector<std::pair<K, const char*>> kits;
        if (stage == 0) kits = {{K::Precast, "on the caster"}};
        else if (stage == 1)
            kits = {{target_impact_kit(look), "on the target"}, {K::Cast, "on the caster"},
                    {K::CasterImpact, "on the caster"}};
        else if (stage == 2) kits = {{K::Missile, "in flight"}};
        else kits = {{K::State, "on the spawn while it lasts"}};
        bool any_model = false;
        for (const auto& [kit, where] : kits) {
            const assets::SpellKitLook& k = look.kit(kit);
            std::string line = std::format("  {} {}: ", assets::spell_kit_name(kit), where);
            if (k.empty()) {
                out.push_back(line + "nothing");
                continue;
            }
            std::string models;
            for (const assets::SpellModel& m : k.models) {
                any_model = true;
                const bool reads = model_of(*idx, assets::m2_file_name(m.m2model), s.sequence).model != nullptr;
                const std::string at = m.attach >= 0
                                           ? std::format("attach{} at {}", m.attach, assets::spell_point_name(m.point))
                                           : std::string(assets::spell_point_name(m.point));
                models += std::format("{}{} {}{}{}", models.empty() ? "" : "; ", at, m.m2model,
                                      m.scale != 1.0f ? std::format(" x{:g}", m.scale) : std::string(),
                                      reads ? "" : " (does not read)");
            }
            std::string sound;
            for (const assets::SpellSoundFile& f : k.sound)
                sound += std::format("{}{}{}{}", sound.empty() ? "sound " : ", ", f.file,
                                     k.sound.size() > 1 ? std::format(" {}", f.weight) : std::string(),
                                     sound_of(*idx, f.file) ? "" : " (not found)");
            if (!sound.empty() && stage == 3) sound += " (not played: a lasting look is silent)";
            line += models;
            if (!models.empty() && !sound.empty()) line += "; ";
            out.push_back(line + sound);
        }
        if (!any_model) out.push_back("  no model at this stage: EQ's own effect plays");
        for (const std::string& n : notes) out.push_back("  " + n);
    }
    return out;
}

bool register_m2_effects() {
    static const bool registered =
        register_effect_source(EffectSource{m2_spell_effect, m2_effect_texture, m2_model_effect, m2_spell_sound,
                                            m2_spawn_model_effect, m2_try_spell_block, m2_untry_spell_blocks,
                                            m2_describe_spell});
    return registered;
}

} // namespace hailstone::game
