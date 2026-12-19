#include "game/light_list.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <initializer_list>
#include <string_view>

#include <glm/geometric.hpp>

#include "assets/model.h"
#include "assets/spell_effects.h"
#include "core/saturate.h"
#include "game/inventory.h"
#include "game/particles.h"
#include "game/world_state.h"
#include "net/item_packets.h"

namespace hailstone::game {

std::vector<LightSource> select_lights(std::span<const assets::PointLight> zone_lights,
                                       std::span<const LightSource> dynamic, const glm::vec3& center, float range,
                                       std::size_t max, float lamp_strength) {
    if (!(lamp_strength > 0.0f)) zone_lights = {};
    auto by_distance = [&](std::vector<std::pair<float, LightSource>>& v) {
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    };
    std::vector<std::pair<float, LightSource>> near_dynamic, near_zone;
    for (const auto& l : dynamic)
        if (l.radius > 0.0f) near_dynamic.emplace_back(glm::distance(l.position, center), l);
    for (const auto& l : zone_lights) {
        if (!(l.radius > 0.0f)) continue;
        // How far the light's sphere is from the centre (0 inside it).
        float gap = std::max(0.0f, glm::distance(l.position, center) - l.radius);
        if (gap > range) continue;
        near_zone.emplace_back(gap, LightSource{l.position, l.color, l.radius});
    }
    by_distance(near_dynamic);
    by_distance(near_zone);
    std::vector<LightSource> out;
    for (auto& [d, l] : near_dynamic)
        if (out.size() < max) out.push_back(l);
    for (auto& [d, l] : near_zone)
        if (out.size() < max) out.push_back(l);
    return out;
}

std::vector<LightSource> select_carried_lights(std::span<const LightSource> others,
                                               const std::optional<LightSource>& player, const glm::vec3& center,
                                               float range, std::size_t budget, std::size_t effects, std::size_t lamps) {
    std::vector<LightSource> out;
    if (player && player->radius > 0.0f && budget) out.push_back(*player);
    budget -= out.size();
    budget -= std::min(budget, effects);
    budget -= std::min({budget, lamps, std::size_t{8}});
    if (!budget) return out;
    const auto first = out.size();
    for (const auto& l : others) {
        const float reach = range + l.radius;
        const auto delta = l.position - center;
        if (l.radius > 0.0f && glm::dot(delta, delta) <= reach * reach) out.push_back(l);
    }
    auto distance2 = [&](const LightSource& l) {
        const auto delta = l.position - center;
        return glm::dot(delta, delta);
    };
    const auto n = std::min(out.size() - first, budget);
    std::partial_sort(out.begin() + first, out.begin() + first + n, out.end(),
                      [&](const auto& a, const auto& b) { return distance2(a) < distance2(b); });
    out.resize(first + n);
    return out;
}

std::optional<LightSource> scaled_carried_light(const LightSource& light, float strength, float reach) {
    strength = std::clamp(strength, 0.0f, kMaxCarriedLight);
    if (!(strength > 0.0f)) return std::nullopt;
    LightSource out = light;
    out.color *= strength;
    out.radius *= std::clamp(reach, kMinCarriedReach, kMaxCarriedReach);
    return out;
}

std::uint8_t carried_light_value(const Inventory& inventory) {
    // EQEmu InventoryProfile::FindBrightestLightType and lightsource::TypeToLevel. IDs select a
    // colour. Equal levels leave the earlier equipped item in place, including a tie with a pack.
    constexpr auto level = [](std::uint8_t type) {
        constexpr int levels[] = {0, 1, 2, 3, 6, 7, 8, 9, 10, 3, 7, 9, 4, 5, 4, 5};
        return type < std::size(levels) ? levels[type] : 0;
    };
    std::uint8_t worn = 0;
    for (std::int16_t slot = 0; slot <= net::kSlotPowerSource; ++slot) {
        const auto* item = inventory.at(net::ItemSlot::possessions(slot));
        if (item && level(item->light) > level(worn)) worn = item->light;
    }
    // The server compares only the last eligible general slot with the worn winner.
    std::uint8_t general = 0;
    for (std::int16_t slot = net::kSlotGeneral1; slot <= net::kSlotGeneral10; ++slot) {
        const auto* item = inventory.at(net::ItemSlot::possessions(slot));
        if (item && item->item_class == 0 && item->light >= 9 && item->light <= 13) general = item->light;
    }
    return level(general) > level(worn) ? general : worn;
}

std::optional<LightSource> carried_light(std::uint8_t light_value, const glm::vec3& position) {
    // Modern colours and radii by type, independent of the equipment selection levels above.
    struct Look {
        glm::vec3 color;
        float radius;
    };
    static constexpr Look kLooks[] = {
        {{0.00f, 0.00f, 0.00f}, 0.0f},   // 0: none
        {{0.75f, 0.55f, 0.30f}, 45.0f},  // candle
        {{1.00f, 0.65f, 0.35f}, 65.0f},  // torch
        {{0.55f, 0.85f, 0.45f}, 55.0f},  // tiny glowing skull
        {{1.00f, 0.75f, 0.45f}, 70.0f},  // small lantern
        {{1.00f, 0.80f, 0.50f}, 75.0f},  // stein of moggok
        {{1.00f, 0.80f, 0.55f}, 85.0f},  // large lantern
        {{0.90f, 0.90f, 0.80f}, 85.0f},  // flameless lantern
        {{0.75f, 0.80f, 1.00f}, 90.0f},  // globe of stars
        {{0.90f, 0.90f, 1.00f}, 95.0f},  // light globe
        {{0.95f, 0.95f, 1.00f}, 100.0f}, // lightstone
        {{1.00f, 1.00f, 1.00f}, 115.0f}, // greater lightstone
        {{1.00f, 0.55f, 0.35f}, 80.0f},  // fire beetle eye
        {{0.80f, 0.90f, 1.10f}, 110.0f}, // coldlight
        {{1.05f, 1.05f, 1.05f}, 125.0f},
        {{1.10f, 1.10f, 1.10f}, 135.0f},
    };
    if (light_value == 0 || light_value >= std::size(kLooks)) return std::nullopt;
    return LightSource{position, kLooks[light_value].color, kLooks[light_value].radius};
}

std::uint8_t carrier_light_value(const Spawn& spawn, std::uint32_t player_id, const Inventory& inventory) {
    return spawn.id == player_id ? carried_light_value(inventory) : spawn.light_type;
}

float carried_light_lift(const Spawn& spawn) {
    return std::max(kCarriedLightInside, spawn.heights.view_height - spawn.heights.avatar_height + 3.0f);
}

std::optional<LightSource> player_carried_light(const Spawn& player, const Inventory& inventory,
                                                const glm::vec3& controlled_position, bool driving_eye,
                                                std::optional<float> lift) {
    const auto& body = driving_eye ? player.position : controlled_position;
    return carried_light(carried_light_value(inventory),
                         body + glm::vec3(0.0f, 0.0f, lift.value_or(carried_light_lift(player))));
}

std::optional<LightSource> spawn_carried_light(const Spawn& spawn, std::optional<float> lift) {
    const auto position = spawn.display_valid ? spawn.display_position : spawn.position;
    return carried_light(spawn.light_type, position + glm::vec3(0.0f, 0.0f, lift.value_or(carried_light_lift(spawn))));
}

LightSource char_select_key_light(const glm::vec3& feet, float height, const glm::vec3& camera) {
    height = std::max(height, 1.0f);
    const glm::vec3 chest = feet + glm::vec3(0.0f, 0.0f, height * 0.6f);
    glm::vec3 to_camera(camera.x - chest.x, camera.y - chest.y, 0.0f);
    float flat = glm::length(to_camera);
    to_camera = flat > 1e-3f ? to_camera / flat : glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 left(-to_camera.y, to_camera.x, 0.0f); // the camera's left, seen from the model
    const float reach = std::max(flat, 2.0f * height);
    LightSource l;
    l.position = chest + to_camera * (reach * 0.7f) + left * (reach * 0.35f) +
                 glm::vec3(0.0f, 0.0f, height * 0.5f + reach * 0.25f);
    // A little warm against the daylight; twice the white a carried light gives, as its falloff (light_pool) is
    // steep over the camera distance (tuned in clz at noon).
    l.color = glm::vec3(1.9f, 1.8f, 1.64f);
    l.radius = std::max(glm::length(l.position - chest) * 2.5f, 40.0f);
    return l;
}

bool particle_glows(const assets::EmitterDefinition& definition) {
    // Find threads are emissive guide lines; pooling all their colours would wash a broad patch of ground white.
    if (definition.billboard == kTrailStrandBillboard) return false;
    std::string name = definition.texture;
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto any = [&](std::initializer_list<std::string_view> words) {
        return std::any_of(words.begin(), words.end(), [&](std::string_view w) { return name.find(w) != std::string::npos; });
    };
    if (definition.additive) return !any({"smoke", "dust", "rock", "cloud", "water", "dark"});
    return any({"flame", "fire", "flare", "explosion", "electric", "zap", "spark", "glow", "burst", "star", "corona",
                "globe", "glitter", "pulse", "lightn", "ember", "lava"});
}

float effect_light_score(const LightSource& light, const glm::vec3& camera) {
    const float luma = glm::dot(light.color, glm::vec3(0.2126f, 0.7152f, 0.0722f));
    const float gap = std::max(glm::distance(light.position, camera) - light.radius, 0.0f);
    return luma * light.radius / (gap + 40.0f); // same falloff as the point shadow picker
}

std::vector<LightSource> particle_lights(const ParticleSystem& particles,
                                         const ParticleTextureColor& texture_color,
                                         std::size_t max, std::optional<glm::vec3> camera) {
    if (!max) return {};
    struct Glow {
        glm::vec3 position{0.0f};
        glm::vec3 color{0.0f};
        float weight = 0.0f; // the particles' opacity, summed
        float spread = 0.0f; // their RMS distance from the centre
        std::size_t next = 0; // one-based index in a spatial bucket
    };
    std::vector<Glow> glows;
    // In small or tightly clustered effects the linear search wins. Once 24 distinct groups exist,
    // index their centres in 12-unit cells. Keep the earliest match even across a cell boundary.
    std::vector<std::size_t> heads;
    constexpr float reach = 12.0f;
    auto cell = [](glm::vec3 p) {
        glm::uvec3 xyz;
        for (int i = 0; i < 3; ++i)
            xyz[i] = static_cast<std::uint32_t>(saturate_cast<std::int32_t>(std::floor(p[i] / reach)));
        return xyz;
    };
    auto bucket = [&](glm::uvec3 c) {
        return ((c.x * 73856093u) ^ (c.y * 19349663u) ^ (c.z * 83492791u)) & (heads.size() - 1);
    };
    auto link = [&](std::size_t i) {
        auto& first = heads[bucket(cell(glows[i].position))];
        glows[i].next = first;
        first = i + 1;
    };
    // One lookup per used bitmap, including misses. EDD flipbooks share a single file and need no frame list.
    std::vector<std::optional<glm::vec3>> frames;
    for (const Emitter& e : particles.emitters()) {
        if (e.particles.empty() || !particles.glows(e.definition)) continue;
        const auto& d = particles.definitions()[e.definition];
        std::optional<glm::vec3> atlas;
        frames.clear();
        frames.resize(d.texture_frames.size());
        Glow g;
        glm::vec3 origin(0.0f);
        float distance2 = 0.0f;
        for (const Particle& p : e.particles) {
            if (p.hidden || !(p.color.a > 0.0f)) continue;
            // Streaks use length and ramp_height for their extent. Mesh triangles supply their own corners.
            // Only reject collapsed sprites, never ones that happen to be outside the camera's view.
            if (d.billboard != kTriangleBillboard &&
                (p.width == 0.0f || p.size_factor == 0.0f || p.ramp_height == 0.0f ||
                 (d.billboard == 1 ? p.length == 0.0f : p.height == 0.0f || p.ramp_width == 0.0f)))
                continue;
            const auto frame = frames.empty() ? 0 : p.frame % frames.size();
            auto& tint = frames.empty() ? atlas : frames[frame];
            if (!tint) {
                const auto& name = frames.empty() ? d.texture : d.texture_frames[frame];
                tint = texture_color ? texture_color(name).value_or(glm::vec3(0.0f)) : glm::vec3(1.0f);
            }
            const glm::vec3 color = glm::vec3(p.color) * *tint;
            if (color == glm::vec3(0.0f)) continue;
            const float size = std::sqrt(std::max(p.width * p.height, 0.0f)) * p.size_factor;
            const float w = p.color.a * std::clamp(size / 3.0f, 0.1f, 1.0f);
            // Measure from the first contributor to keep the variance precise far from the zone origin.
            // A single pass gives centre, spread and tint exactly the same set of particles.
            if (g.weight == 0.0f) origin = p.position;
            const glm::vec3 offset = p.position - origin;
            g.position += offset * w;
            distance2 += glm::dot(offset, offset) * w;
            g.color += color * w;
            g.weight += w;
        }
        if (g.weight < 0.05f) continue;
        g.position /= g.weight;
        g.color /= g.weight;
        g.spread = std::sqrt(std::max(distance2 / g.weight - glm::dot(g.position, g.position), 0.0f));
        g.position += origin;
        if (heads.empty() && glows.size() == 24) {
            heads.resize(std::bit_ceil(particles.emitters().size() * 2));
            for (std::size_t i = 0; i < glows.size(); ++i) link(i);
        }
        std::size_t match = glows.size();
        auto consider = [&](std::size_t i) {
            const glm::vec3 delta = glows[i].position - g.position;
            if (i < match && glm::dot(delta, delta) < reach * reach) match = i;
        };
        if (heads.empty()) {
            for (std::size_t i = 0; i < match; ++i) consider(i);
        } else {
            const auto c = cell(g.position);
            for (int z = -1; z <= 1; ++z)
                for (int y = -1; y <= 1; ++y)
                    for (int x = -1; x <= 1; ++x) {
                        const auto key = bucket(c + glm::uvec3(x, y, z));
                        for (auto n = heads[key]; n; n = glows[n - 1].next) consider(n - 1);
                    }
        }
        if (match == glows.size()) {
            glows.push_back(g);
            if (!heads.empty()) link(match);
            continue;
        }
        auto* near = &glows[match];
        const auto old = near->position;
        float w = near->weight + g.weight;
        near->position = (near->position * near->weight + g.position * g.weight) / w;
        near->color = (near->color * near->weight + g.color * g.weight) / w;
        near->spread = std::max(near->spread, g.spread);
        near->weight = w;
        // A weighted merge can move the centre into another bucket.
        if (!heads.empty() && bucket(cell(old)) != bucket(cell(near->position))) {
            auto* n = &heads[bucket(cell(old))];
            while (*n != match + 1) n = &glows[*n - 1].next;
            *n = near->next;
            link(match);
        }
    }
    std::vector<LightSource> out;
    std::vector<float> scores;
    scores.reserve(std::min(max, glows.size()));
    out.reserve(scores.capacity());
    for (const Glow& g : glows) {
        float strength = std::min(g.weight / 6.0f, 1.0f);
        LightSource l{g.position, g.color * (1.2f * strength), std::clamp(40.0f + g.spread * 2.5f, 40.0f, 100.0f)};
        const float score = camera ? effect_light_score(l, *camera) : glm::dot(l.color, glm::vec3(0.2126f, 0.7152f, 0.0722f));
        if (!std::isfinite(score) || (scores.size() == max && score <= scores.back())) continue;
        if (scores.size() == max) {
            scores.pop_back();
            out.pop_back();
        }
        const auto pos = std::upper_bound(scores.begin(), scores.end(), score, std::greater<float>{});
        out.insert(out.begin() + (pos - scores.begin()), l);
        scores.insert(pos, score);
    }
    return out;
}

std::vector<LightSource> EffectLightPicker::pick(std::span<const LightSource> lights, std::size_t max,
                                                 const glm::vec3& camera, double now) {
    const float step =
        last_ ? static_cast<float>(std::clamp(now - *last_, 0.0, 1.0)) / kEffectLightFadeSeconds : 0.0f;
    last_ = now;
    for (Track& t : tracks_) t.seen = false;
    // Each candidate to the nearest unclaimed track of last frame, strongest first (particle_lights' order).
    std::vector<std::size_t> track(lights.size());
    for (std::size_t i = 0; i < lights.size(); ++i) {
        std::size_t best = tracks_.size();
        float nearest = kEffectLightMatch * kEffectLightMatch;
        for (std::size_t j = 0; j < tracks_.size(); ++j) {
            if (tracks_[j].seen) continue;
            const glm::vec3 d = tracks_[j].light.position - lights[i].position;
            if (const float d2 = glm::dot(d, d); d2 <= nearest) {
                nearest = d2;
                best = j;
            }
        }
        if (best == tracks_.size()) tracks_.push_back({});
        tracks_[best].light = lights[i];
        tracks_[best].seen = true;
        track[i] = best;
    }
    // The `max` strongest, those picked last frame counted kEffectLightKeep times.
    std::vector<std::pair<float, std::size_t>> scores;
    scores.reserve(lights.size());
    for (std::size_t i = 0; i < lights.size(); ++i) {
        const float score = effect_light_score(lights[i], camera) * (tracks_[track[i]].picked ? kEffectLightKeep : 1.0f);
        if (std::isfinite(score)) scores.emplace_back(score, track[i]);
    }
    const std::size_t n = std::min(max, scores.size());
    std::partial_sort(scores.begin(), scores.begin() + static_cast<std::ptrdiff_t>(n), scores.end(),
                      [](const auto& a, const auto& b) { return a.first > b.first; });
    for (Track& t : tracks_) t.picked = false;
    for (std::size_t i = 0; i < n; ++i) tracks_[scores[i].second].picked = true;
    for (Track& t : tracks_) t.fade = std::clamp(t.fade + (t.picked ? step : -step), 0.0f, 1.0f);
    // A light gone or left out fades where it was last; one faded out is forgotten.
    std::erase_if(tracks_, [](const Track& t) { return !t.picked && t.fade <= 0.0f; });

    std::vector<LightSource> out;
    std::vector<const Track*> leaving;
    for (const Track& t : tracks_) {
        if (t.fade <= 0.0f) continue;
        if (t.picked) out.push_back({t.light.position, t.light.color * t.fade, t.light.radius});
        else leaving.push_back(&t);
    }
    const std::size_t kept = std::min({max, kEffectLightLeavingMax, leaving.size()});
    std::partial_sort(leaving.begin(), leaving.begin() + static_cast<std::ptrdiff_t>(kept), leaving.end(),
                      [](const Track* a, const Track* b) { return a->fade > b->fade; });
    for (std::size_t i = 0; i < kept; ++i)
        out.push_back({leaving[i]->light.position, leaving[i]->light.color * leaving[i]->fade, leaving[i]->light.radius});
    return out;
}

} // namespace hailstone::game
