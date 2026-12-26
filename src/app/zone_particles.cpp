#include "render/scene_services.h"
#include "app/zone_particles.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <tuple>

#include "assets/zone.h"
#include "core/ascii_case.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "render/particle_renderer.h"

namespace hailstone::app {

ZoneParticles::~ZoneParticles() = default;

assets::ZoneFire measure_flame_cloud(game::ParticleSystem& sim, std::uint32_t definition, const glm::mat4& node) {
    assets::ZoneFire f;
    glm::mat4 at = node;
    at[3] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    sim.clear();
    if (!sim.add_fixture(definition, at)) return f;
    // Burn for one particle lifetime first, so the oldest particles have risen as far as they ever will (potranquility's
    // arc_brazier pillars live 5 s; a fixed second measured only their lower third). Capped to keep a zone's load short.
    const auto& d = sim.definitions()[definition];
    const float life = d.lifetime > 0.0f ? d.lifetime : sim.emitters().front().duration;
    constexpr float kStep = 0.05f;
    const int warm = static_cast<int>(std::ceil(std::clamp(life, 1.0f, kMaxFlameWarmup) / kStep));
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (int step = 0; step < warm + 20; ++step) {
        sim.update(kStep, {});
        if (step < warm) continue;
        for (const auto& p : sim.emitters().front().particles) {
            if (p.color.a < 0.15f) continue;
            glm::vec3 r(glm::vec2(p.width * 0.3f * p.size_factor), p.height * 0.35f * p.size_factor);
            lo = glm::min(lo, p.position - r);
            hi = glm::max(hi, p.position + r);
        }
    }
    if (!(hi.x >= lo.x)) return f;
    f.base = glm::vec3((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f, lo.z);
    // The cloud's reach is wider and taller than the flame it shows, its edges thin.
    f.width = std::max(hi.x - lo.x, hi.y - lo.y) * 0.75f;
    f.height = (hi.z - lo.z) * 0.85f;
    return f;
}

ZoneParticles::ZoneParticles(const assets::Zone& zone)
    : particles_(zone.particle_definitions), zone_(zone) {
    std::size_t made = 0;
    std::vector<assets::FlameHue> hues;
    hues.reserve(zone.particle_definitions.size());
    for (const auto& d : zone.particle_definitions) {
        hues.push_back(assets::flame_emitter_hue(d));
        flame_definitions_.push_back(hues.back() != assets::FlameHue::None);
    }
    game::ParticleSystem sim(zone.particle_definitions);
    // The measured flames by definition and node rotation (rounded): most fixtures share a few.
    std::map<std::tuple<std::uint32_t, std::array<int, 9>>, assets::ZoneFire> measured;
    for (std::size_t i = 0; i < zone.particle_fixtures.size(); ++i) {
        const auto& f = zone.particle_fixtures[i];
        const bool flame = f.definition < hues.size() && hues[f.definition] != assets::FlameHue::None;
        const auto key = f.name.empty() ? 0u : static_cast<std::uint32_t>(i + 1);
        if (!particles_.add_fixture(f.definition, f.transform, key)) continue;
        ++made;
        flame_.push_back(flame);
        if (!flame) continue;
        std::array<int, 9> rot{};
        for (int c = 0; c < 3; ++c)
            for (int r = 0; r < 3; ++r) rot[c * 3 + r] = static_cast<int>(std::lround(f.transform[c][r] * 20.0f));
        const auto measure_key = std::make_tuple(f.definition, rot);
        auto it = measured.find(measure_key);
        if (it == measured.end())
            it = measured.emplace(measure_key, measure_flame_cloud(sim, f.definition, f.transform)).first;
        assets::ZoneFire fire = it->second;
        if (!(fire.height > 0.05f)) continue;
        fire.hue = hues[f.definition];
        if (key) measured_.emplace(key, fire);
        fire.base += glm::vec3(f.transform[3]);
        fires_.push_back(fire);
        fire_fixture_keys_.push_back(key);
    }
    if (made == 0) return;
    log::info("zone particles: {} emitters ({} flames, {} kinds measured) from {} cloud definitions", made,
              std::count(flame_.begin(), flame_.end(), 1), measured.size(),
              zone.particle_definitions.empty() ? 0 : zone.particle_definitions.size() - 1);
}

ZoneParticles::ZoneParticles(render::VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir,
                             const assets::Zone& zone)
    : ZoneParticles(zone) {
    make_renderer(vk, game, shader_dir);
}

void ZoneParticles::make_renderer(render::VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir) {
    if (empty() && replaced_.empty()) return; // one a script stopped may start again
    renderer_ = render::make_scene_resource<render::ParticleRenderer>(vk, game, shader_dir);
    renderer_->set_texture_reader([&zone = zone_](const std::string& name) { return zone.read_file(name); });
}

ZoneParticles::ZoneParticles(render::Renderer& renderer, const GameDir& game, const std::filesystem::path& shader_dir,
                             const assets::Zone& zone)
    : ZoneParticles(zone) {
    make_renderer(renderer, game, shader_dir);
}

void ZoneParticles::make_renderer(render::Renderer& renderer, const GameDir& game, const std::filesystem::path&) {
    if (empty() && replaced_.empty()) return; // one a script stopped may start again
    portable_ = std::make_unique<render::PortableParticles>(renderer, game,
        [&zone = zone_](const std::string& name) { return zone.read_file(name); });
}

void ZoneParticles::restore(const Replacements& changes) {
    for (const auto& [key, change] : changes) {
        (void)key;
        update_named_emitter(change.name, change.position, change.seconds < 0.0 ? -1 : 0,
                             static_cast<float>(change.seconds));
    }
}

std::vector<assets::ZoneFire> ZoneParticles::light_sources(const std::vector<assets::ZoneFire>& meshes) const {
    if (density_ <= 0.0f) return assets::merge_fires(meshes, {});
    auto clouds = fires_;
    for (const auto& [key, change] : replaced_) {
        auto it = measured_.find(key);
        if (change.seconds < 0.0 || it == measured_.end()) continue;
        auto fire = it->second;
        fire.base += change.position;
        clouds.push_back(fire);
    }
    return assets::merge_fires(meshes, clouds);
}

std::vector<game::SceneObstacle> ZoneParticles::obstacles() const {
    std::vector<game::SceneObstacle> out;
    const auto& definitions = particles_.definitions();
    const auto& emitters = particles_.emitters();
    out.reserve(emitters.size());
    for (const auto& e : emitters) {
        if (e.definition >= definitions.size()) continue;
        const auto& d = definitions[e.definition];
        const float span = std::max({d.width, d.width_end, d.height_start, d.height_end});
        const float radius = 0.5f * span * std::max(d.scale1, d.scale2) * e.scale * e.shape_scale;
        if (!std::isfinite(e.origin.x) || !std::isfinite(e.origin.y) || !std::isfinite(e.origin.z) ||
            !std::isfinite(radius) || !(radius > 0.0f))
            continue;
        out.push_back({e.origin, radius});
    }
    return out;
}

bool ZoneParticles::update_named_emitter(std::string_view name, const glm::vec3& position,
                                         std::int32_t lifetime_ms, float remaining_seconds) {
    const auto& fixtures = zone_.particle_fixtures;
    const auto fixture = std::find_if(fixtures.begin(), fixtures.end(),
                                      [&](const auto& item) { return iequals(item.name, name); });
    if (fixture == fixtures.end()) return false;
    const auto key = static_cast<std::uint32_t>(fixture - fixtures.begin() + 1);
    particles_.stop(key);
    auto& change = replaced_[key];
    change = {fixture->name, {}, -1.0};
    if (lifetime_ms >= 0) {
        auto transform = fixture->transform;
        for (int axis = 0; axis < 3; ++axis)
            if (position[axis] != 0.0f) transform[3][axis] = position[axis];
        const auto lifetime = lifetime_ms > 0 ? lifetime_ms : fixture->lifetime_ms;
        if (particles_.add_fixture(fixture->definition, transform, key, lifetime, density_, remaining_seconds)) {
            change.position = glm::vec3(transform[3]);
            const auto& e = particles_.emitters().back();
            change.seconds = e.persistent ? 0.0 : e.duration;
        }
    }
    const auto fire = std::find(fire_fixture_keys_.begin(), fire_fixture_keys_.end(), key);
    if (fire == fire_fixture_keys_.end()) return measured_.contains(key);
    fires_.erase(fires_.begin() + (fire - fire_fixture_keys_.begin()));
    fire_fixture_keys_.erase(fire);
    return true;
}

bool ZoneParticles::update(float dt, const glm::vec3& viewer) {
    bool changed = false;
    for (auto& [key, change] : replaced_) {
        if (change.seconds <= 0.0) continue;
        change.seconds -= dt;
        if (change.seconds <= 0.0) {
            change.seconds = -1.0;
            changed |= measured_.contains(key);
        }
    }
    particles_.set_viewer(viewer);
    particles_.update(dt, {});
    flame_.clear();
    for (const auto& emitter : particles_.emitters())
        flame_.push_back(flame_definitions_[emitter.definition] && !replaced_.contains(emitter.key.local().value_or(0)));
    if (renderer_) renderer_->prepare(particles_);
    if (portable_) {
        portable_->upload_textures();
        portable_->request_textures(particles_);
    }
    return changed;
}

void ZoneParticles::append(std::vector<render::rhi::Draw>& draws, const glm::mat4& view_proj,
                           const glm::mat4& view, bool modern, render::PortableParticleFrame* frame) {
    if (portable_)
        portable_->append(draws, view_proj, view, particles_, modern, modern ? flame_ : std::span<const std::uint8_t>{},
                          frame, true);
}

void ZoneParticles::draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view,
                         float glow, bool flames, const render::SceneLighting* modern) {
    if (renderer_)
        renderer_->draw(frame, view_proj, view, particles_, glow, flames ? std::span<const std::uint8_t>{} : flame_,
                        modern, true);
}

bool ZoneParticles::in_view(const glm::mat4& view_proj) const {
    return renderer_ && render::particles_in_view(particles_, view_proj, flame_);
}

} // namespace hailstone::app
