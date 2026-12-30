#include "render/scene_services.h"
#include "app/actor_glows.h"

#include <algorithm>

#include "assets/character.h"
#include "core/log.h"
#include "render/particle_renderer.h"

namespace hailstone::app {

ActorGlows::ActorGlows() = default;
ActorGlows::~ActorGlows() = default;

ActorGlows::ActorGlows(render::VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir)
    : vk_(&vk), game_(&game), shader_dir_(shader_dir) {}

ActorGlows::ActorGlows(render::Renderer& renderer, const GameDir& game) : portable_renderer_(&renderer), game_(&game) {}

std::uint32_t ActorGlows::take_key() {
    if (!free_keys_.empty()) {
        const std::uint32_t key = free_keys_.back();
        free_keys_.pop_back();
        return key;
    }
    const std::uint32_t key = next_key_;
    next_key_ += kKeysPerGlow;
    return key;
}

void ActorGlows::stop(Live& live) {
    for (Glow& g : live.glows) {
        if (!g.key) continue; // a redress transferred this entry to another list
        game::EffectStills::stop(particles_, g.key, 0, g.layers);
        free_keys_.push_back(g.key);
    }
    live.glows.clear();
}

void ActorGlows::update(float dt, std::span<const ActorEmitters::Actor> actors,
                        const ActorEmitters::BoneWorld& bone_world, const DrawnClip& drawn_clip) {
    for (auto& [id, live] : live_) live.seen = false;
    for (const ActorEmitters::Actor& a : actors) {
        if (!a.mesh || a.mesh->glows.empty()) continue;
        Live& live = live_[a.id];
        live.seen = true;
        if (live.incarnation != a.incarnation || live.mesh_serial != a.mesh->serial.value() ||
            live.glows.size() != a.mesh->glows.size()) {
            Live previous;
            if (live.incarnation == a.incarnation) previous.glows.swap(live.glows);
            else stop(live);
            live.incarnation = a.incarnation;
            live.mesh_serial = a.mesh->serial.value();
            for (const assets::MeshGlow& mg : a.mesh->glows) {
                if (mg.held_item) {
                    auto old = std::find_if(previous.glows.begin(), previous.glows.end(),
                                            [&](const Glow& g) { return g.key && g.source == mg; });
                    if (old != previous.glows.end()) {
                        live.glows.push_back(std::move(*old));
                        old->key = 0; // the surviving layers and their key belong to the new list
                        continue;
                    }
                }
                Glow g;
                g.source = mg;
                g.run = mg.spawn_bones ? game::start_extra_spawn_model_effect(mg.model, mg.scale)
                                       : game::start_extra_model_effect(mg.model, mg.scale, mg.own);
                if (!g.run) log::debug("actor {}: glow {} gives no effect", a.id, mg.model);
                g.key = take_key();
                live.glows.push_back(std::move(g));
            }
            stop(previous);
        }
        for (std::size_t i = 0; i < live.glows.size(); ++i) {
            Glow& g = live.glows[i];
            if (!g.run) continue;
            const assets::MeshGlow& mg = a.mesh->glows[i];
            if (a.hands_only && !mg.held_item) {
                game::EffectStills::stop(particles_, g.key, 0, g.layers);
                g.layers = 0;
                continue;
            }
            glm::mat4 bone(1.0f);
            if (mg.spawn_bones) {
                // On the spawn's own bones, its tracks on the M2 sequence its clip was made of.
                const assets::AnimationClip* clip = nullptr;
                float time = 0.0f, scale = 1.0f;
                bool loop = true;
                std::optional<assets::SequenceBlend> from;
                if (!a.in_view || !drawn_clip || !drawn_clip(a.id, clip, time, loop, scale, from) || !clip ||
                    clip->source_sequence < 0) {
                    game::EffectStills::stop(particles_, g.key, 0, g.layers);
                    g.layers = 0;
                    continue;
                }
                const game::EffectRun::SpawnBone on_spawn = [&](int b, glm::mat4& world) {
                    return bone_world(a.id, b, world);
                };
                g.run->set_spawn_pose(on_spawn, static_cast<std::size_t>(clip->source_sequence),
                                      assets::clip_source_time_ms(*clip, time, loop), from ? &*from : nullptr, scale);
            } else if (!a.in_view || (mg.bone >= 0 && !bone_world(a.id, mg.bone, bone))) {
                // Out of view, or its bone not drawn: nothing shows, and it waits.
                game::EffectStills::stop(particles_, g.key, 0, g.layers);
                g.layers = 0;
                continue;
            }
            if (view_) g.run->set_view(*view_);
            if (!g.run->update(dt, bone * mg.local)) {
                // An effect that ends (a source's looping one should not): it shows nothing more.
                game::EffectStills::stop(particles_, g.key, 0, g.layers);
                g.layers = 0;
                g.run.reset();
                continue;
            }
            layers_.clear();
            g.run->layers(layers_);
            const float opacity = a.fade.effect(mg.head, mg.held_item, mg.secondary);
            if (opacity < 1.0f) {
                for (auto& layer : layers_) {
                    for (auto& q : layer.quads) q.color.a *= opacity;
                    for (auto& v : layer.triangles) v.color.a *= opacity;
                }
            }
            g.layers = stills_.show(particles_, g.key, layers_, g.layers, kKeysPerGlow);
        }
    }
    for (auto it = live_.begin(); it != live_.end();) {
        if (it->second.seen) {
            ++it;
            continue;
        }
        stop(it->second);
        it = live_.erase(it);
    }
    if (!renderer_ && vk_ && game_ && !live_.empty()) {
        renderer_ = render::make_scene_resource<render::ParticleRenderer>(*vk_, *game_, shader_dir_);
        // The extensions' textures (their readers are safe on any thread).
        renderer_->set_texture_reader([](const std::string& name) { return game::read_extra_effect_texture(name); },
                                      true);
    }
    if (!portable_ && portable_renderer_ && game_ && !live_.empty())
        portable_ = std::make_unique<render::PortableParticles>(
            *portable_renderer_, *game_, [](const std::string& name) { return game::read_extra_effect_texture(name); });
}

void ActorGlows::prepare() {
    if (renderer_) renderer_->upload_textures();
    if (portable_) portable_->upload_textures();
}

void ActorGlows::request_textures() {
    if (renderer_) renderer_->request_textures(particles_);
    if (portable_) portable_->request_textures(particles_);
}

void ActorGlows::draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view, float glow,
                      const render::SceneLighting* modern) {
    if (renderer_ && !live_.empty()) renderer_->draw(frame, view_proj, view, particles_, glow, {}, modern);
}

bool ActorGlows::in_view(const glm::mat4& view_proj) const {
    return renderer_ && !live_.empty() && render::particles_in_view(particles_, view_proj);
}

void ActorGlows::append(std::vector<render::rhi::Draw>& draws, const glm::mat4& view_proj, const glm::mat4& view,
                        bool modern, render::PortableParticleFrame* frame) {
    if (portable_ && !live_.empty()) portable_->append(draws, view_proj, view, particles_, modern, {}, frame);
}

void ActorGlows::wait_idle() {
    if (portable_) portable_->wait_idle();
}

void ActorGlows::clear() {
    for (auto& [id, live] : live_) stop(live);
    live_.clear();
}

std::size_t ActorGlows::running() const {
    std::size_t n = 0;
    for (const auto& [id, live] : live_)
        for (const Glow& g : live.glows) n += g.run ? 1 : 0;
    return n;
}

} // namespace hailstone::app
