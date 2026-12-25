#include "render/flora_selection.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "assets/texture.h"
#include "assets/texture_overrides.h"
#include "assets/zone.h"
#include "assets/zone_flora.h"
#include "core/frame_sections.h"
#include "core/log.h"
#include "render/culling.h"
#include "render/scene_lighting.h"

namespace hailstone::render {

namespace {
glm::vec3 to_linear(const glm::vec3& c) {
    auto one = [](float v) {
        v = std::max(v, 0.0f);
        return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    };
    return {one(c.r), one(c.g), one(c.b)};
}
} // namespace

bool lawn_needs_cut(const SceneLighting& lighting) {
    return lighting.reveal_origin.w > 0.0f || lighting.reveal_roof.w > 0.0f;
}

std::vector<std::uint32_t> FloraSelection::texture_slots(const assets::Zone& zone, std::uint32_t max_textures,
                                                         const std::function<void(const assets::Image&)>& add) {
    std::vector<std::uint32_t> slots;
    std::uint32_t held = 1; // slot 0: the caller's white
    // Each definition's texture, once per name.
    std::vector<std::pair<std::string, std::uint32_t>> loaded;
    for (const auto& def : zone.flora.definitions) {
        std::uint32_t slot = 0;
        auto it = std::find_if(loaded.begin(), loaded.end(), [&](const auto& l) { return l.first == def.texture; });
        if (it != loaded.end()) {
            slot = it->second;
        } else if (held < max_textures) {
            std::optional<std::vector<std::byte>> data;
            for (const auto& donor : zone.flora.donors)
                if ((data = donor->read(def.texture))) break;
            if (!zone.flora.grower) data = zone.read_file(def.texture);
            std::optional<std::span<const std::byte>> bytes;
            if (data) bytes = std::span<const std::byte>(*data);
            if (auto image = assets::decode_game_texture(def.texture, bytes, {.reads_alpha = true})) {
                slot = held++;
                add(*image);
            } else {
                log::debug("flora texture {} not found", def.texture);
                // Hailstone's zone flora leaves out a donor's plant without its picture (elddar.eqg's flowers
                // name a texture it does not hold) rather than drawing it white; an EQG zone's own keeps slot 0.
                if (zone.flora.grower) slot = kNoTexture;
            }
            loaded.emplace_back(def.texture, slot);
        }
        slots.push_back(slot);
    }
    return slots;
}

FloraSelection::FloraSelection(const assets::Zone& zone) : zone_(zone) {}

void FloraSelection::set_reach(float reach) { reach_ = std::clamp(reach, kFloraReach, kMaxFloraReach); }

void FloraSelection::set_density(float density) {
    density_ = std::isnan(density) ? 1.0f : std::clamp(density, kMinGrassDensity, kMaxGrassDensity);
}

void FloraSelection::set_pushers(std::span<const glm::vec4> pushers) {
    pushers_.assign(pushers.begin(),
                    pushers.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(pushers.size(), kMaxFloraPushers)));
}

void FloraSelection::set_distant(bool show) {
    if (distant_ == show) return;
    distant_ = show;
    if (const auto& grower = zone_.flora.grower)
        growth_.regrow([&](std::uint32_t tile) { return grower->has_land(tile); });
}

void FloraSelection::grow_tiles(const glm::vec3& camera) {
    const auto& flora = zone_.flora;
    // Let go of the tiles well out of reach (a tile's width past it), so the memory follows the reach.
    const float keep = reach_ + flora.tile_size * 2.0f;
    const glm::vec2 c(camera);
    const auto in_keep = [&](std::uint32_t t) {
        const auto& tile = flora.tiles[t];
        const glm::vec2 nearest = glm::clamp(c, tile.min, tile.min + glm::vec2(flora.tile_size));
        return glm::dot(nearest - c, nearest - c) <= keep * keep;
    };
    // Queue the missing and stale ones nearest first, a few at a time, so the queue follows the camera. Growing a
    // tile takes milliseconds (its lawn's squares, their cover, the edge softening): on the frame it stalled the
    // scene's recording each time a new tile came into reach. The cover test is made here, on the frame's side,
    // since it reads the world objects; it holds no reference to them.
    growth_.update(near_tiles_, in_keep, [&](std::uint32_t tile) -> FloraGrowth<Grown>::Job {
        const glm::vec2 lo = flora.tiles[tile].min, hi = lo + glm::vec2(flora.tile_size);
        CoverTest extra = cover_ ? cover_(lo - assets::kFloraCoverMargin, hi + assets::kFloraCoverMargin)
                                 : CoverTest{};
        return [grower = flora.grower, tile, extra = std::move(extra), distant = distant_] {
            return grow_tile(*grower, tile, extra, distant);
        };
    });
}

FloraSelection::Grown FloraSelection::grow_tile(const assets::ZoneFloraGrower& grower, std::uint32_t t,
                                                const CoverTest& extra, bool distant) {
    Grown g;
    grower.grow(t, g.plants, nullptr, extra, distant);
    // The lawn first, by the coarsest stride that keeps each patch; the order within each part kept.
    auto lawn_at = [](std::uint32_t at_least) {
        return [at_least](const assets::FloraInstance& p) {
            return p.definition == assets::kLawnDefinition && lawn_patch_stride(glm::vec2(p.position)) >= at_least;
        };
    };
    auto begin = g.plants.begin();
    auto four = std::stable_partition(begin, g.plants.end(), lawn_at(4));
    auto two = std::stable_partition(four, g.plants.end(), lawn_at(2));
    auto lawn = std::stable_partition(two, g.plants.end(), lawn_at(1));
    g.lawn_end = {static_cast<std::uint32_t>(four - begin), static_cast<std::uint32_t>(two - begin),
                  static_cast<std::uint32_t>(lawn - begin)};
    return g;
}

void FloraSelection::regrow(glm::vec2 lo, glm::vec2 hi) {
    const auto& flora = zone_.flora;
    growth_.regrow([&](std::uint32_t t) {
        const glm::vec2 tile_lo = flora.tiles[t].min - assets::kFloraCoverMargin;
        const glm::vec2 tile_hi = flora.tiles[t].min + glm::vec2(flora.tile_size) + assets::kFloraCoverMargin;
        return tile_lo.x <= hi.x && tile_lo.y <= hi.y && tile_hi.x >= lo.x && tile_hi.y >= lo.y;
    });
}

FloraSelection::Selected FloraSelection::select(const glm::mat4& view_proj, const glm::vec3& camera, bool coverage,
                                                bool lawn, std::span<FloraPlant> out_span, bool sections) {
    Selected selected;
    const auto& flora = zone_.flora;
    if (flora.empty()) return selected;
    std::optional<core::frame_sections::Lap> lap;
    if (sections) lap.emplace("grass tiles");
    const std::uint32_t capacity = static_cast<std::uint32_t>(std::min<std::size_t>(out_span.size(), kMaxPlants));
    FloraPlant* out = out_span.data();
    for (auto& step : lawn_) step.clear();
    std::size_t lawn_count = 0;
    std::uint32_t count = 0;
    const float reach = reach_;
    const float reach2 = reach * reach;
    const Frustum frustum = frustum_from(view_proj);
    const float widest_blade = lawn_blade_width(kLawnMid, density_);
    // The tiles within reach of the camera (in the plane), nearest first, so the plants near the camera are never the
    // ones kMaxPlants leaves out.
    near_tiles_.clear();
    const glm::vec2 c(camera);
    for (std::uint32_t t = 0; t < flora.tiles.size(); ++t) {
        const auto& tile = flora.tiles[t];
        glm::vec2 nearest = glm::clamp(c, tile.min, tile.min + glm::vec2(flora.tile_size));
        float d2 = glm::dot(nearest - c, nearest - c);
        if (d2 <= reach2) near_tiles_.emplace_back(d2, t);
    }
    std::sort(near_tiles_.begin(), near_tiles_.end());
    if (flora.grower) grow_tiles(camera);
    if (lap) lap->mark("grass tiles", "grass plants");
    for (const auto& [tile_d2, t] : near_tiles_) {
        const auto& tile = flora.tiles[t];
        if (count + lawn_count >= capacity) break;
        // A grown zone's tile (assets::ZoneFloraGrower), or the zone's own plants.
        std::span<const assets::FloraInstance> plants;
        // The lawn's patches a far tile may skip: [skip_from, skip_to), those no stride at its nearest point keeps.
        std::uint32_t skip_from = 0, skip_to = 0;
        if (flora.grower) {
            auto it = growth_.grown().find(t);
            if (it == growth_.grown().end()) continue; // not grown yet: next frame
            plants = it->second.plants;
            const std::uint32_t stride = lawn_stride(std::sqrt(tile_d2));
            const auto& ends = it->second.lawn_end;
            skip_from = stride >= 4 ? ends[0] : stride >= 2 ? ends[1] : ends[2];
            skip_to = ends[2];
        } else {
            plants = std::span<const assets::FloraInstance>(flora.instances).subspan(tile.first, tile.count);
        }
        for (std::uint32_t j = 0; j < plants.size() && count + lawn_count < capacity; ++j) {
            if (j == skip_from && skip_to > skip_from) {
                j = skip_to - 1;
                continue;
            }
            const auto& p = plants[j];
            const std::uint32_t i = flora.grower ? t * 65537u + j : tile.first + j; // the plant's own key
            glm::vec3 d = p.position - camera;
            float dist2 = glm::dot(d, d);
            if (dist2 > reach2) continue;
            if (p.definition == assets::kLawnDefinition) {
                if (!lawn) continue;
                const float dist = std::sqrt(dist2);
                // Further out fewer patches, the ones kept wider: the same cover (lawn_patch_fade, lawn_patch_side).
                const std::uint32_t own = lawn_patch_stride(glm::vec2(p.position));
                const float thin = lawn_patch_fade(own, dist);
                if (thin <= 0.0f) continue;
                const float side = lawn_patch_side(own, dist) * (p.width / assets::kLawnCell);
                // Grow tiles in all directions for camera turns. Only visible patches need the draw's
                // instance budget and up to 735 vertices each at the default density.
                if (!box_in_frustum(frustum, lawn_patch_bounds(p, side, widest_blade))) continue;
                float fade = std::clamp((reach - dist) / (reach * 0.2f), 0.0f, 1.0f);
                if (fade <= 0.0f) continue;
                FloraPlant g;
                g.position_turn = glm::vec4(p.position, 0.0f);
                g.size = glm::vec4(side, p.height * fade * thin, p.slope.x, p.slope.y);
                g.color = p.color;
                g.flags = static_cast<std::uint32_t>(std::lround(std::clamp(p.cover, 0.0f, 1.0f) * 255.0f));
                lawn_[lawn_step(dist)].push_back(g);
                ++lawn_count;
                continue;
            }
            // Past kFloraReach, a share of the plants by distance, the same ones from frame to frame (by index).
            float share = 1.0f;
            if (dist2 > kFloraReach * kFloraReach) {
                const float rank = static_cast<float>((i * 2654435761u) >> 8 & 0xffffu) / 65536.0f;
                const float keep = flora_keep(std::sqrt(dist2));
                if (rank >= keep) continue;
                if (coverage) share = flora_coverage(keep, rank);
            }
            // Behind the camera, out of reach of the view.
            glm::vec4 clip = view_proj * glm::vec4(p.position + glm::vec3(0.0f, 0.0f, p.height * 0.5f), 1.0f);
            if (clip.w < -std::max(p.width, p.height)) continue;
            const auto& def = flora.definitions[p.definition];
            // Into the ground over the last fifth of the reach.
            float fade = std::clamp((reach - std::sqrt(dist2)) / (reach * 0.2f), 0.0f, 1.0f);
            if (fade <= 0.0f) continue;
            std::uint32_t quarter = 4;
            if (def.quad_texture) quarter = static_cast<std::uint32_t>(std::clamp(def.texture_index, 0, 3));
            FloraPlant g;
            g.position_turn = glm::vec4(p.position, glm::radians(p.rotation));
            fade *= share;
            g.size = glm::vec4(p.width * fade, p.height * fade, def.sway ? def.sway_displacement : 0.0f,
                               def.sway ? std::max(def.sway_period, 0.1f) : 0.0f);
            if (def.inherit_vertex_color) g.color = p.color; // the terrain's colour (RGBA bytes), 0x80 the neutral grey
            const std::uint32_t slot = p.definition < definition_slot_.size() ? definition_slot_[p.definition] : 0;
            if (slot == kNoTexture) continue;
            g.flags = (slot & 0xffu) | quarter << 8 | (def.cross ? 0x800u : 0u);
            out[count++] = g;
        }
    }
    // The lawn after the pictured plants, by step.
    std::uint32_t total = count;
    for (std::size_t k = 0; k < lawn_.size(); ++k) {
        selected.lawn_first[k] = total;
        selected.lawn_count[k] = static_cast<std::uint32_t>(lawn_[k].size());
        if (!lawn_[k].empty()) std::memcpy(out + total, lawn_[k].data(), lawn_[k].size() * sizeof(FloraPlant));
        total += selected.lawn_count[k];
    }
    selected.plants = count;
    selected.total = total;
    if (lap) lap->mark("grass plants");
    return selected;
}

FloraFrame FloraSelection::frame(const SceneLighting& lighting, bool modern, std::uint32_t samples) const {
    // The light is the shaders' (flora.vert, flora.frag): the frame's lighting as the zone took it, and for the classic
    // lighting the scene's ambient and half its sun (display values), the same for every plant.
    FloraFrame ff;
    ff.classic = glm::vec4(
        to_linear(glm::min(glm::vec3(lighting.ambient) + glm::vec3(lighting.directional) * 0.5f, glm::vec3(1.0f))),
        modern ? 1.0f : 0.0f);
    ff.params.x = static_cast<float>(pushers_.size());
    ff.params.y = static_cast<float>(samples);
    std::copy(pushers_.begin(), pushers_.end(), ff.pushers.begin());
    return ff;
}

FloraPush FloraSelection::push(const glm::mat4& view_proj, double seconds, double seconds_before) const {
    // The clock wraps: across the wrap the last frame's time is taken as this frame's (no motion for that frame).
    const double wrapped = std::fmod(seconds, 4096.0);
    const double before = std::fmod(seconds_before, 4096.0) <= wrapped ? std::fmod(seconds_before, 4096.0) : wrapped;
    return FloraPush{view_proj, glm::vec4(static_cast<float>(wrapped), static_cast<float>(before), 0.0f, 0.0f),
                     glm::vec4(0.0f), glm::vec4(kLawnFull, kLawnNear, kLawnMid, 0.0f),
                     glm::vec4(static_cast<float>(lawn_lod_blades(0, density_)),
                               static_cast<float>(lawn_lod_blades(1, density_)),
                               static_cast<float>(lawn_lod_blades(2, density_)), 0.0f)};
}

LawnLod FloraSelection::lawn_draw_of(std::size_t step, bool same_eye) const {
    return {lawn_draw_blades(step, density_, same_eye), kLawnLods[lawn_lod(lawn_step_start(step))].segments};
}

} // namespace hailstone::render
