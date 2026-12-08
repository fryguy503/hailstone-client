#include "game/effect_hooks.h"

#include <algorithm>
#include <exception>

#include <glm/gtc/constants.hpp>

#include "assets/spell_effects.h"
#include "game/particles.h"

#include "core/hook_list.h"
#include "core/log.h"

namespace hailstone::game {

namespace {

core::HookList<EffectSource, 8>& sources() {
    static core::HookList<EffectSource, 8> list;
    return list;
}

} // namespace

bool register_effect_source(const EffectSource& source) { return source.spell_stage && sources().add(source); }

std::size_t effect_source_count() { return sources().size(); }

void truncate_effect_sources_for_tests(std::size_t count) { sources().truncate_for_tests(count); }

bool start_extra_spell_effect(const SpellStageRequest& request, std::vector<StageEffect>& out, bool& replaces) {
    replaces = false;
    out.clear();
    for (const EffectSource& s : sources().entries()) {
        try {
            bool r = false;
            if (s.spell_stage(request, out, r)) {
                replaces = r;
                return true;
            }
        } catch (const std::exception& e) {
            log::warn("spell {} effect {} stage {}: an extension's effect failed: {}", request.spell, request.effect,
                      static_cast<int>(request.stage), e.what());
        }
        out.clear();
    }
    return false;
}

bool start_extra_spell_sound(const SpellStageRequest& request, std::vector<StageSound>& out, bool& replaces) {
    replaces = false;
    out.clear();
    for (const EffectSource& s : sources().entries()) {
        if (!s.spell_sound) continue;
        try {
            bool r = false;
            if (s.spell_sound(request, out, r)) {
                replaces = r;
                return true;
            }
        } catch (const std::exception& e) {
            log::warn("spell {} effect {} stage {}: an extension's sound failed: {}", request.spell, request.effect,
                      static_cast<int>(request.stage), e.what());
        }
        out.clear();
    }
    return false;
}

std::unique_ptr<EffectRun> start_extra_model_effect(std::string_view model, float scale, bool item_parts) {
    for (const EffectSource& s : sources().entries()) {
        if (!s.model_effect) continue;
        try {
            if (auto run = s.model_effect(model, scale, item_parts)) return run;
        } catch (const std::exception& e) {
            log::warn("{}: an extension's effect failed: {}", model, e.what());
        }
    }
    return nullptr;
}

std::unique_ptr<EffectRun> start_extra_spawn_model_effect(std::string_view model, float scale) {
    for (const EffectSource& s : sources().entries()) {
        if (!s.spawn_model_effect) continue;
        try {
            if (auto run = s.spawn_model_effect(model, scale)) return run;
        } catch (const std::exception& e) {
            log::warn("{}: an extension's effect failed: {}", model, e.what());
        }
    }
    return nullptr;
}

bool try_extra_spell_block(bool effect, std::int32_t number, std::string_view keys, std::string* why) {
    for (const EffectSource& s : sources().entries()) {
        if (!s.try_spell_block) continue;
        try {
            return s.try_spell_block(effect, number, keys, why);
        } catch (const std::exception& e) {
            if (why) *why = std::string("an extension failed: ") + e.what();
            return false;
        }
    }
    if (why) *why = "no extension gives spells looks (the M2 extension is not built in)";
    return false;
}

bool untry_extra_spell_blocks(bool effect, std::int32_t number) {
    bool any = false;
    for (const EffectSource& s : sources().entries())
        if (s.untry_spell_blocks) any = s.untry_spell_blocks(effect, number) || any;
    return any;
}

std::vector<std::string> describe_extra_spell(const SpellStageRequest& request) {
    std::vector<std::string> out;
    for (const EffectSource& s : sources().entries()) {
        if (!s.describe_spell) continue;
        try {
            for (std::string& line : s.describe_spell(request)) out.push_back(std::move(line));
        } catch (const std::exception& e) {
            out.push_back(std::string("an extension failed: ") + e.what());
        }
    }
    return out;
}

void EffectStills::stop(ParticleSystem& particles, std::uint32_t key, std::size_t from, std::size_t shown) {
    for (std::size_t i = from; i < shown; ++i) particles.stop(EmitterKey{key + static_cast<std::uint32_t>(i)});
}

std::size_t EffectStills::show(ParticleSystem& particles, std::uint32_t key, std::span<const EffectLayer> layers,
                               std::size_t shown_before, std::size_t max_layers) {
    const std::size_t shown = std::min(layers.size(), max_layers);
    for (std::size_t l = 0; l < shown; ++l) {
        const EffectLayer& layer = layers[l];
        const bool mesh = !layer.triangles.empty();
        const std::string id = layer.texture + '|' + std::to_string(layer.grid.x) + 'x' + std::to_string(layer.grid.y) +
                               (layer.additive ? "+" : "a") + (mesh ? "t" : layer.streak ? "s" : "") +
                               (mesh && layer.wrap ? "w" + std::to_string(layer.wrap) : "");
        auto [slot, fresh] = definitions_.try_emplace(id, 0);
        if (fresh) {
            assets::EmitterDefinition d;
            d.name = "extension:" + id;
            d.texture = layer.texture;
            d.additive = layer.additive ? 1u : 0u;
            d.no_zwrite = 1;
            d.frames = std::max(1u, layer.grid.x * layer.grid.y);
            d.grid = glm::max(layer.grid, glm::uvec2(1));
            if (mesh) {
                d.billboard = kTriangleBillboard;
                d.wrap = layer.wrap;
            }
            else if (layer.streak) d.billboard = kTailBillboard;
            slot->second = particles.add_definition(std::move(d));
        }
        quads_.clear();
        for (std::size_t t = 0; mesh && t + 2 < layer.triangles.size(); t += 3) {
            const EffectVertex* c = &layer.triangles[t];
            Particle p;
            p.position = (c[0].position + c[1].position + c[2].position) / 3.0f;
            float reach = 0.0f;
            for (int i = 0; i < 3; ++i) {
                p.axes[i] = c[i].position - p.position;
                p.uvs[static_cast<std::size_t>(i)] = c[i].uv;
                reach = std::max(reach, glm::length(p.axes[i]));
            }
            // Its width and height: what the renderer's culling and sorting take it to reach.
            p.width = p.height = 2.0f * reach;
            p.color = c[0].color;
            p.lifetime = 1.0f;
            quads_.push_back(p);
        }
        for (const EffectQuad& q : layer.quads) {
            Particle p;
            p.position = q.position;
            p.width = q.size.x;
            p.height = q.size.y;
            p.color = q.color;
            p.frame = q.cell;
            p.rotation = q.spin * 256.0f / glm::pi<float>(); // 512ths of a turn
            p.lifetime = 1.0f;
            if (layer.streak) {
                p.axes[1] = q.along;
                p.height = glm::length(q.along);
            }
            quads_.push_back(p);
        }
        const auto k = key + static_cast<std::uint32_t>(l);
        if (quads_.empty()) particles.stop(EmitterKey{k});
        else particles.set_still(k, slot->second, std::span<const Particle>(quads_));
    }
    stop(particles, key, shown, shown_before);
    return shown;
}

std::optional<std::vector<std::byte>> read_extra_effect_texture(std::string_view name) {
    for (const EffectSource& s : sources().entries()) {
        if (!s.read_texture) continue;
        try {
            if (auto bytes = s.read_texture(name)) return bytes;
        } catch (const std::exception& e) {
            log::warn("{}: an extension's effect texture failed: {}", name, e.what());
        }
    }
    return std::nullopt;
}

} // namespace hailstone::game
