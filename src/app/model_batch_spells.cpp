#include "app/model_batch_spells.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "core/game_dir.h"
#include "core/ini_file.h"
#include "core/log.h"
#include "game/appearance.h"
#include "game/race_models.h"
#include "game/spawn_heights.h"

namespace hailstone::app {

namespace {

// The spell number the batch tries each look as (game::try_extra_spell_block): of the pack's own range, so never
// looked up in the archive folder, and past any number a pack's own blocks use.
constexpr std::int32_t kPictureSpell = 2'100'000'000;
// The figure: race 4 (wood elf), gender 1, at spawn size 6 (the model viewer's default, a normal human).
constexpr std::uint16_t kFigureRace = 4;
constexpr std::uint8_t kFigureGender = 1;
constexpr float kFigureSize = 6.0f;
// The steps the stages are run by.
constexpr float kStep = 1.0f / 60.0f;
// The unseen play's steps, at each of which what shows is taken into the camera's view.
constexpr float kBoundsStep = 0.1f;
// Each figure turned this far toward the other (radians), so a cast at the hands reads as aimed across the strip.
constexpr float kFacing = 0.6f;
// The camera's height above the strip's middle, as an angle (radians).
constexpr float kAbove = 0.17f;
// The keys of the layers' still emitters (game::EffectStills): 16 a run, from here up.
constexpr std::uint32_t kFirstKey = 0xffd00000u;
constexpr std::size_t kLayersPerRun = 16;

// The spell points' offsets (Resources/SPOffsets.ini), as the client reads them.
assets::SpOffsetLookup sp_offsets(const GameDir& game) {
    auto offsets = std::make_shared<IniFile>();
    if (auto path = game.find("Resources/SPOffsets.ini")) offsets->load(*path);
    return [offsets](std::string_view section, std::string_view key) {
        std::optional<float> v;
        if (auto value = offsets->get(section, key)) v = std::strtof(value->c_str(), nullptr);
        return v;
    };
}

} // namespace

SpellStrip::SpellStrip(render::VkContext& vk, const GameDir& game, const assets::CharacterLibrary& library,
                       const std::filesystem::path& shader_dir)
    : vk_(vk), game_(game), shader_dir_(shader_dir), spell_points_(sp_offsets(game)) {
    renew_renderer();

    const game::RaceModel* race = game::find_race_model(kFigureRace, kFigureGender);
    if (!race) {
        missing_ = "no model for race 4, gender 1";
        return;
    }
    model_ = library.model(race->code);
    if (!model_) {
        missing_ = "the figure's model " + std::string(race->code) + " is not in the game folder";
        return;
    }
    game::Appearance look;
    game::normalize_appearance(look, kFigureRace);
    mesh_ = library.dress(*model_, look);
    // Its size as the client sizes a spawn of the race (SetHeights).
    auto text = [&](std::string_view file) {
        auto bytes = game.read(file);
        return bytes ? std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size()) : std::string();
    };
    const game::HeightTables heights = game::parse_height_tables(text("racedata.txt"), text("Resources/moddat.ini"));
    game::SpawnHeights h;
    h.height = kFigureSize;
    game::set_heights(h, game::height_inputs(&heights, kFigureRace, kFigureGender, false), 0.0f, 1.0f);
    const float scale = h.model_scale > 0.0f ? h.model_scale : 1.0f;
    const float z = render::ActorRenderer::model_z_offset(*model_, scale, &heights);
    const float tall = std::max((model_->bounds_max.z - model_->bounds_min.z) * scale, 1.0f);
    spacing_ = tall * 1.4f;
    chest_ = z + model_->bounds_min.z * scale + tall * 0.6f;
    stand_ = model_->clip("P01") ? model_->clip("P01") : model_->clip("");
    // A casting clip (formats/characters.md "Clips": T02 to T04, the EQG models' MCST, GCST and DCST): the first the
    // model has. Only for the picture's look; which a spell plays in game is not the batch's concern.
    for (const char* code : {"T02", "T03", "T04"})
        if (!casting_) casting_ = model_->clip(code);
    for (std::size_t i = 0; i < draws_.size(); ++i) {
        render::ActorDraw& a = draws_[i];
        a.model = model_.get();
        a.mesh = mesh_.get();
        // The caster on the camera's left (-Y, the camera looking along -X), the target on its right.
        a.position = glm::vec3(0.0f, i == 0 ? -spacing_ : spacing_, z);
        a.yaw = i == 0 ? kFacing : -kFacing;
        a.scale = scale;
        a.clip = stand_;
        a.motion_key = 1000001 + i;
    }
}

SpellStrip::~SpellStrip() { finish(); }

bool SpellStrip::has_figure(std::string* why) const {
    if (model_) return true;
    if (why) *why = missing_;
    return false;
}

void SpellStrip::renew_renderer() {
    renderer_.reset();
    renderer_ = std::make_unique<render::ParticleRenderer>(vk_, game_, shader_dir_);
    // An extension's effect textures (game/effect_hooks.h), its readers safe on any thread.
    renderer_->set_texture_reader([](const std::string& name) { return game::read_extra_effect_texture(name); }, true);
}

glm::mat4 SpellStrip::world_of(int slot) const {
    if (slot == 1) {
        // The missile, flying from the caster's chest to the target's: its x along the flight (+Y), z up.
        const float along = std::clamp((time_ - kPrecast) / kFlight, 0.0f, 1.0f);
        glm::mat4 m(1.0f);
        m[0] = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
        m[1] = glm::vec4(-1.0f, 0.0f, 0.0f, 0.0f);
        m[3] = glm::vec4(0.0f, -spacing_ + 2.0f * spacing_ * along, chest_, 1.0f);
        return m;
    }
    // At the figure's feet, turned as it is.
    const render::ActorDraw& a = draws_[slot == 0 ? 0 : 1];
    glm::mat4 m = render::ActorRenderer::draw_matrix(a);
    for (int c = 0; c < 3; ++c) m[c] = glm::vec4(glm::normalize(glm::vec3(m[c])), 0.0f);
    m[3] = glm::vec4(a.position, 1.0f);
    return m;
}

game::EffectPoints SpellStrip::points_of(int slot) {
    game::EffectPoints points{};
    if (slot == 1) return points;
    const render::ActorDraw& a = draws_[slot == 0 ? 0 : 1];
    const auto& sp = spell_points_.of(*a.model);
    for (std::size_t p = 0; p < points.size(); ++p) {
        glm::mat4 bone;
        if (!((sp.mask >> p) & 1u) || !render::ActorRenderer::bone_world(a, sp.bone[p], bone)) continue;
        points[p] = glm::vec3((bone * sp.local[p])[3]);
    }
    return points;
}

void SpellStrip::play(game::EffectStage stage, int slot) {
    game::SpellStageRequest request;
    request.spell = static_cast<std::uint32_t>(kPictureSpell);
    request.stage = stage;
    std::vector<game::StageEffect> effects;
    bool replaces = false;
    if (!game::start_extra_spell_effect(request, effects, replaces)) return;
    for (game::StageEffect& e : effects)
        if (e.run) {
            runs_.push_back(Run{std::move(e.run), e.on_caster ? 0 : slot, stage, next_key_, 0, {}});
            next_key_ += kLayersPerRun;
        }
}

void SpellStrip::end_stage(game::EffectStage stage) {
    for (Run& r : runs_)
        if (r.run && r.stage == stage) r.run->finish(); // what it made plays out
}

void SpellStrip::pose() {
    // The caster casts until it lands, then stands; the target stands. Both play on from the start.
    draws_[0].clip = casting_ && time_ < landing() ? casting_ : stand_;
    for (render::ActorDraw& a : draws_) a.time = time_;
}

bool SpellStrip::begin(std::int32_t visual, std::string* why) {
    finish();
    std::string tried_why;
    if (!game::try_extra_spell_block(false, kPictureSpell, "spell_visual = " + std::to_string(visual) + "\n",
                                     &tried_why)) {
        if (why) *why = tried_why;
        return false;
    }
    tried_ = true;
    next_key_ = kFirstKey;
    time_ = 0.0f;
    flying_ = landed_ = missile_ = false;
    pose();
    play(game::EffectStage::Cast, 0);
    return true;
}

void SpellStrip::step(float dt) {
    // The stages' turns: casting ends and the missile is thrown; it lands.
    if (!flying_ && time_ >= kPrecast) {
        flying_ = true;
        end_stage(game::EffectStage::Cast);
        const std::size_t before = runs_.size();
        play(game::EffectStage::Missile, 1);
        missile_ = runs_.size() > before;
    }
    if (flying_ && !landed_ && time_ >= landing()) {
        landed_ = true;
        end_stage(game::EffectStage::Missile);
        play(game::EffectStage::Impact, 2);
        play(game::EffectStage::State, 2);
    }
    time_ += dt;
    pose();
    for (Run& r : runs_) {
        if (!r.run) continue;
        r.run->set_view(view_);
        r.run->set_points(points_of(r.slot));
        if (!r.run->update(dt, world_of(r.slot))) {
            r.run.reset(); // it has ended: nothing more of it shows
            r.shown.clear();
        }
    }
}

void SpellStrip::collect() {
    for (Run& r : runs_) {
        r.shown.clear();
        if (r.run) r.run->layers(r.shown);
    }
}

void SpellStrip::advance_to(float t) {
    while (time_ + 1e-4f < t) step(std::min(kStep, t - time_));
    collect();
}

bool SpellStrip::start(std::int32_t visual, std::string* why) {
    if (!model_) {
        if (why) *why = missing_;
        return false;
    }
    // Played through once unseen, from in front, for what the camera must take in: the figures' rest bounds, and
    // every quad and triangle it shows at each step.
    if (!begin(visual, why)) return false;
    view_ = glm::lookAtRH(glm::vec3(50.0f, 0.0f, 5.0f), glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0, 0, 1));
    lo_ = glm::vec3(1e30f);
    hi_ = glm::vec3(-1e30f);
    auto add = [&](const glm::vec3& p) {
        lo_ = glm::min(lo_, p);
        hi_ = glm::max(hi_, p);
    };
    for (const render::ActorDraw& a : draws_) {
        const glm::mat4 m = render::ActorRenderer::draw_matrix(a);
        for (int c = 0; c < 8; ++c)
            add(glm::vec3(m * glm::vec4(c & 1 ? a.model->bounds_max.x : a.model->bounds_min.x,
                                        c & 2 ? a.model->bounds_max.y : a.model->bounds_min.y,
                                        c & 4 ? a.model->bounds_max.z : a.model->bounds_min.z, 1.0f)));
    }
    bool showed = false;
    for (float t = kBoundsStep; t < duration() + kBoundsStep * 0.5f; t += kBoundsStep) {
        advance_to(t);
        for (const Run& r : runs_)
            for (const game::EffectLayer& layer : r.shown) {
                for (const game::EffectQuad& q : layer.quads) {
                    const float half = std::max(q.size.x, q.size.y) * 0.5f + glm::length(q.along) * 0.5f;
                    add(q.position - glm::vec3(half));
                    add(q.position + glm::vec3(half));
                    showed = true;
                }
                for (const game::EffectVertex& v : layer.triangles) {
                    add(v.position);
                    showed = true;
                }
            }
    }
    // A runaway particle far off is not worth shrinking the picture for: the strip's own width, three times over,
    // bounds it.
    const glm::vec3 middle(0.0f, 0.0f, draws_[0].position.z);
    const glm::vec3 reach(spacing_ * 3.0f);
    lo_ = glm::max(lo_, middle - reach);
    hi_ = glm::min(hi_, middle + reach);
    const bool has_missile = missile_;
    if (!showed) {
        finish();
        if (why) *why = "the look shows nothing (its models do not read, or it has none the picture plays)";
        return false;
    }
    // Then readied for the frames, at its start.
    if (!begin(visual, why)) return false;
    missile_ = has_missile;
    return true;
}

void SpellStrip::fit(render::FlyCamera& camera, float tan_half_x, float tan_half_y, float& far) {
    const glm::vec3 centre = (lo_ + hi_) * 0.5f, half = (hi_ - lo_) * 0.5f;
    const glm::vec3 toward(std::cos(kAbove), 0.0f, std::sin(kAbove)); // from the middle to the camera: +X, a little up
    camera.yaw = std::atan2(-toward.y, -toward.x);
    camera.pitch = -std::asin(toward.z);
    const float tx = std::max(tan_half_x, 1e-3f), ty = std::max(tan_half_y, 1e-3f);
    const float distance = std::max(half.y / tx, half.z / ty) * 1.08f + half.x;
    camera.position = centre + toward * distance;
    camera.near_plane = std::max(0.01f, (distance - half.x) * 0.25f);
    far = distance + glm::length(half) * 2.0f;
    view_ = camera.view();
}

void SpellStrip::prepare() {
    for (Run& r : runs_) r.layers = stills_.show(particles_, r.key, r.shown, r.layers, kLayersPerRun);
    renderer_->prepare(particles_);
}

void SpellStrip::draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view) {
    renderer_->draw(frame, view_proj, view, particles_);
}

void SpellStrip::finish() {
    for (Run& r : runs_) game::EffectStills::stop(particles_, r.key, 0, r.layers);
    runs_.clear();
    if (tried_) game::untry_extra_spell_blocks(false, kPictureSpell);
    tried_ = false;
}

} // namespace hailstone::app
