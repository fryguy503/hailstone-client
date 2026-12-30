#include "render/flora_selection.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>

#include "assets/texture.h"
#include "assets/texture_overrides.h"
#include "assets/zone.h"
#include "assets/zone_flora.h"
#include "core/frame_sections.h"
#include "core/log.h"
#include "render/culling.h"
#include "render/rhi.h"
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

FloraSelection::FloraSelection(const assets::Zone& zone)
    : zone_(zone), close_waiting_(zone.flora.grower ? 1 : 0) {
    const unsigned hardware = std::thread::hardware_concurrency();
    growth_.set_thread_counts(flora_helper_count(hardware), flora_play_helper_count(hardware));
}

void FloraSelection::set_full_distance(float units) {
    const float full = std::isnan(units) ? kLawnFull : std::clamp(units, kLawnFull, kMaxLawnFull);
    curve_ = glm::vec3(1.0f, kLawnNear / kLawnFull, kLawnMid / kLawnFull) * full;
    place_plain();
}

void FloraSelection::set_far_start(float units) {
    if (std::isnan(units)) return;
    curve_.y = std::max(units, curve_.x + kFarStartGap);
    place_plain();
}

void FloraSelection::set_tuning(const LawnTuning& tuning) {
    tuning_ = tuning;
    place_plain();
}

void FloraSelection::place_plain() {
    curve_.z = tuning_.plain_at > 0.0f ? std::max(tuning_.plain_at, curve_.y + kFarStartGap)
                                       : curve_.y * kLawnMid / kLawnNear;
}

float FloraSelection::past(float off) const {
    if (off <= curve_.x) return off / curve_.x * kLawnFull;
    if (off <= curve_.y) return kLawnFull + (off - curve_.x) / (curve_.y - curve_.x) * (kLawnNear - kLawnFull);
    return kLawnNear + (off - curve_.y) / (curve_.z - curve_.y) * (kLawnMid - kLawnNear);
}

void FloraSelection::set_reach(float reach) { reach_ = std::clamp(reach, kFloraReach, kMaxFloraReach); }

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

void FloraSelection::set_loading(bool loading) {
    if (loading_ == loading) return;
    loading_ = loading;
    growth_.set_loading(loading);
    if (loading) {
        loading_since_ = std::chrono::steady_clock::now();
        return;
    }
    if (!zone_.flora.grower) return;
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - loading_since_).count();
    std::size_t grown = 0, left = 0, close_grown = 0, close_total = 0;
    const auto& flora = zone_.flora;
    const glm::vec2 player(from_);
    for (const auto& entry : near_tiles_) {
        const std::uint32_t tile = entry.second;
        const auto it = growth_.grown().find(tile);
        if (it != growth_.grown().end() && !it->second.stale) ++grown;
        else if (!growth_.failed(tile)) ++left;
        if (flora_tile_close(player, flora.tiles[tile].min, flora.tile_size)) {
            ++close_total;
            if (it != growth_.grown().end() && !it->second.stale) ++close_grown;
        }
    }
    log::info("flora: loading screen helpers off after {:.2f} s; {} of {} nearby tiles grown, {} still to grow, "
              "{} of {} close tiles grown",
              seconds, grown, near_tiles_.size(), left, close_grown, close_total);
}

void FloraSelection::grow_tiles(const glm::vec3& camera, float reach) {
    const auto& flora = zone_.flora;
    // Let go of the tiles well out of reach (a tile's width past it), so the memory follows the reach.
    const float keep = reach + flora.tile_size * 2.0f;
    const glm::vec2 c(camera);
    const auto in_keep = [&](std::uint32_t t) {
        const auto& tile = flora.tiles[t];
        const glm::vec2 nearest = glm::clamp(c, tile.min, tile.min + glm::vec2(flora.tile_size));
        return glm::dot(nearest - c, nearest - c) <= keep * keep;
    };
    // A far tile keeps just the stride-four and coarser patches. Restore
    // the fine ones with 256 units to spare before they can be seen, which is by the distance from the player.
    const auto from_player = [&](std::uint32_t t) {
        const glm::vec2 at(from_), lo = flora.tiles[t].min;
        return glm::distance(at, glm::clamp(at, lo, lo + glm::vec2(flora.tile_size)));
    };
    const float restore = std::min(tuning_.wide_at * 2.0f, kLawnFarStart) + 2.0f * assets::kZoneFloraTile;
    // Let go of further out than they come back, so a player going to and fro does not grow a tile again and again.
    const float compact_at = std::max(kLawnFarStart, restore + assets::kZoneFloraTile);
    for (const auto& [d2, tile] : near_tiles_) {
        if (from_player(tile) > restore) continue;
        const auto it = growth_.grown().find(tile);
        if (it != growth_.grown().end() && it->second.omitted) growth_.refresh(tile);
    }
    // Queue the missing and stale ones nearest first, a few at a time, so the queue follows the camera. Growing a
    // tile takes milliseconds (its lawn's squares, their cover, the edge softening): on the frame it stalled the
    // scene's recording each time a new tile came into reach. The cover test is made here, on the frame's side,
    // since it reads the world objects; it holds no reference to them.
    growth_.update(near_tiles_, in_keep, [&](std::uint32_t tile) -> FloraGrowth<Grown>::Job {
        const glm::vec2 lo = flora.tiles[tile].min, hi = lo + glm::vec2(flora.tile_size);
        CoverTest extra = cover_ ? cover_(lo - assets::kFloraCoverMargin, hi + assets::kFloraCoverMargin)
                                 : CoverTest{};
        const bool compact = from_player(tile) > compact_at;
        return [grower = flora.grower, tile, extra = std::move(extra), distant = distant_, compact,
                night = flora.night, lo] {
            return grow_tile(*grower, tile, extra, distant, compact, night, lo);
        };
    });
}

FloraSelection::Grown FloraSelection::grow_tile(const assets::ZoneFloraGrower& grower, std::uint32_t t,
                                                const CoverTest& extra, bool distant, bool compact,
                                                const assets::NightLifeRules& night, glm::vec2 corner) {
    Grown g;
    grower.grow(t, g.plants, nullptr, extra, distant);
    // Before a far tile lets go of its fine patches, so its swarms do not move as the player comes near.
    assets::place_night_swarms(g.plants, corner, assets::kZoneFloraTile, night, g.swarms);
    // The lawn first, by the coarsest stride that keeps each patch; the order within each part kept.
    auto lawn_at = [](std::uint32_t at_least) {
        return [at_least](const assets::FloraInstance& p) {
            return p.definition == assets::kLawnDefinition && lawn_patch_stride(glm::vec2(p.position)) >= at_least;
        };
    };
    auto begin = g.plants.begin();
    auto eight = std::stable_partition(begin, g.plants.end(), lawn_at(8));
    auto four = std::stable_partition(eight, g.plants.end(), lawn_at(4));
    auto two = std::stable_partition(four, g.plants.end(), lawn_at(2));
    auto lawn = std::stable_partition(two, g.plants.end(), lawn_at(1));
    g.lawn_end = {static_cast<std::uint32_t>(eight - begin), static_cast<std::uint32_t>(four - begin),
                  static_cast<std::uint32_t>(two - begin), static_cast<std::uint32_t>(lawn - begin)};
    if (compact && four != lawn) {
        g.omitted = static_cast<std::uint32_t>(lawn - four);
        g.plants.erase(four, lawn);
        g.plants.shrink_to_fit();
        g.lawn_end[2] = g.lawn_end[3] = g.lawn_end[1];
    }
    g.lawn = lawn_tile_reach(std::span<const assets::FloraInstance>(g.plants).first(g.lawn_end[3]));
    return g;
}

void FloraSelection::night_swarms(const glm::vec3& at, float reach, std::vector<assets::NightSwarm>& out) {
    const auto& flora = zone_.flora;
    if (flora.night.empty()) return;
    const glm::vec2 c(at);
    const auto near = [&](std::uint32_t t) {
        const glm::vec2 lo = flora.tiles[t].min;
        const glm::vec2 off = glm::clamp(c, lo, lo + glm::vec2(flora.tile_size)) - c;
        return glm::dot(off, off) <= reach * reach;
    };
    if (flora.grower) {
        for (const auto& [t, grown] : growth_.grown())
            if (!grown.swarms.empty() && near(t)) out.insert(out.end(), grown.swarms.begin(), grown.swarms.end());
        return;
    }
    for (std::uint32_t t = 0; t < flora.tiles.size(); ++t) {
        if (!near(t)) continue;
        const auto [it, fresh] = own_swarms_.try_emplace(t);
        if (fresh) {
            const auto& tile = flora.tiles[t];
            assets::place_night_swarms(std::span(flora.instances).subspan(tile.first, tile.count), tile.min,
                                       flora.tile_size, flora.night, it->second);
        }
        out.insert(out.end(), it->second.begin(), it->second.end());
    }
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
    if (flora.empty()) {
        close_waiting_ = 0;
        return selected;
    }
    std::optional<core::frame_sections::Lap> lap;
    if (sections) lap.emplace("grass tiles");
    const std::uint32_t capacity = static_cast<std::uint32_t>(std::min<std::size_t>(out_span.size(), kMaxPlants));
    FloraPlant* out = out_span.data();
    for (auto& step : lawn_) step.clear();
    std::size_t lawn_count = 0;
    std::uint32_t count = 0;
    from_ = player_ ? *player_ : camera;
    const float reach = reach_;
    const float reach2 = reach * reach;
    const Frustum frustum = frustum_from(view_proj);
    const float widest_blade = lawn_widest() * assets::kLawnCell;
    // Where no blade stands any more (a Far Grass Density of 0), on lawn_blades' scale.
    const float lawn_end = far_end_; // Far End Distance
    const float outer = lawn ? std::max(reach, lawn_end + glm::distance(camera, from_)) : reach;
    const float bare_from = lawn_lod_blades(1, density_) == 0 ? kLawnNear : std::numeric_limits<float>::infinity();
    // The tiles within reach of the camera (in the plane), or of the lawn round the player, nearest first, so the plants near the camera are never the
    // ones kMaxPlants leaves out.
    near_tiles_.clear();
    const glm::vec2 c(camera);
    for (std::uint32_t t = 0; t < flora.tiles.size(); ++t) {
        const auto& tile = flora.tiles[t];
        glm::vec2 nearest = glm::clamp(c, tile.min, tile.min + glm::vec2(flora.tile_size));
        float d2 = glm::dot(nearest - c, nearest - c);
        if (d2 <= outer * outer) near_tiles_.emplace_back(d2, t);
    }
    std::sort(near_tiles_.begin(), near_tiles_.end());
    if (flora.grower) grow_tiles(camera, outer);
    if (flora.grower) {
        if (!select_timed_) {
            select_timed_ = true;
            select_since_ = std::chrono::steady_clock::now();
        }
        const glm::vec2 player(from_);
        close_waiting_ = 0;
        std::size_t close_tiles = 0;
        for (const auto& entry : near_tiles_) {
            const std::uint32_t tile = entry.second;
            if (!flora_tile_close(player, flora.tiles[tile].min, flora.tile_size)) continue;
            ++close_tiles;
            if (!growth_.ready(tile)) ++close_waiting_;
        }
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - select_since_).count();
        if (!close_logged_ && close_waiting_ == 0) {
            close_logged_ = true;
            log::info("flora: nearby grass ready after {:.2f} s ({} close tiles)", seconds, close_tiles);
        }
        if (!all_logged_ && !near_tiles_.empty()) {
            bool all = true;
            for (const auto& entry : near_tiles_) {
                if (!growth_.ready(entry.second)) {
                    all = false;
                    break;
                }
            }
            if (all) {
                all_logged_ = true;
                log::info("flora: all {} tiles in reach grown after {:.2f} s", near_tiles_.size(), seconds);
            }
        }
    } else {
        close_waiting_ = 0;
    }
    if (lap) lap->mark("grass tiles", "grass plants");
    for (const auto& [tile_d2, t] : near_tiles_) {
        const auto& tile = flora.tiles[t];
        if (count + lawn_count >= capacity) break;
        // A grown zone's tile (assets::ZoneFloraGrower), or the zone's own plants.
        std::span<const assets::FloraInstance> plants;
        // The lawn's patches a far tile may skip: [skip_from, skip_to), those no stride at its nearest point keeps.
        std::uint32_t skip_from = 0, skip_to = 0, omitted = 0;
        if (flora.grower) {
            auto it = growth_.grown().find(t);
            if (it == growth_.grown().end()) continue; // not grown yet: next frame
            plants = it->second.plants;
            // From the player, as its patches measure it below.
            const glm::vec2 at(from_);
            const float tile_off = glm::distance(at, glm::clamp(at, tile.min, tile.min + glm::vec2(flora.tile_size)));
            const std::uint32_t stride = lawn_stride(tile_off, tuning_.wide_at);
            const auto& ends = it->second.lawn_end;
            skip_from = stride >= 8 ? ends[0] : stride >= 4 ? ends[1] : stride >= 2 ? ends[2] : ends[3];
            skip_to = ends[3];
            omitted = it->second.omitted;
            // No lawn drawn, or a tile whose box lies wholly outside the view: skip all its grass in one step and go
            // straight on to the pictured plants. With counting on (the performance window) every patch is still
            // walked, so its off-screen squares are counted.
            if (!lawn) {
                skip_from = 0;
            } else if (!counting_ && it->second.lawn.any) {
                const Box box = lawn_tile_bounds(it->second.lawn, from_, tuning_.wide_at, widest_blade,
                                                 std::max(length_.x, length_.y));
                if (!box_in_frustum(frustum, box)) skip_from = 0;
            }
        } else {
            plants = std::span<const assets::FloraInstance>(flora.instances).subspan(tile.first, tile.count);
        }
        for (std::uint32_t j = 0; j < plants.size() && count + lawn_count < capacity; ++j) {
            if (j == skip_from && skip_to > skip_from) {
                j = skip_to - 1;
                continue;
            }
            const auto& p = plants[j];
            const std::uint32_t i = flora.grower ? t * 65537u + j + omitted : tile.first + j; // the plant's own key
            glm::vec3 d = p.position - camera;
            float dist2 = glm::dot(d, d);
            if (p.definition == assets::kLawnDefinition) {
                if (!lawn) continue;
                // lawn.vert's `past`, on the scale of kLawnFull and the rest (the shader's are stretched instead).
                const float off = glm::distance(p.position, from_), past = this->past(off);
                if (past >= bare_from || off >= lawn_end) continue;
                // Further out fewer patches, the ones kept wider: the same cover (lawn_patch_fade, lawn_patch_side).
                const std::uint32_t own = lawn_patch_stride(glm::vec2(p.position));
                const float thin = lawn_patch_fade(own, off, tuning_.wide_at);
                if (thin <= 0.0f) continue;
                // At the verge of a native world's roads a wide patch could spill across. Limit
                // expansion as cover falls away, keeping full width in a field.
                const float span = lawn_patch_side(own, off, tuning_.wide_at);
                const float side = zone_.native_world
                    ? p.width * (1.0f + (span / assets::kLawnCell - 1.0f) * p.cover)
                    : span * (p.width / assets::kLawnCell);
                // Grow tiles in all directions for camera turns. Only visible patches need the draw's
                // instance budget and up to 735 vertices each at the default density.
                const float length = lawn_length(past, length_.x, length_.y);
                const bool seen = box_in_frustum(frustum, lawn_patch_bounds(p, side, widest_blade, length));
                if (!seen && !counting_) continue;
                const float fade = flora_edge_fade(off, lawn_end, fade_);
                if (fade <= 0.0f) continue;
                FloraPlant g;
                g.position_turn = glm::vec4(p.position, 0.0f);
                const float moss = 1.0f + (moss_height_ - 1.0f) * p.moss;
                g.size = glm::vec4(side, p.height * length * moss * fade * thin, p.slope.x, p.slope.y);
                g.color = p.color;
                const auto of_255 = [](float share) {
                    return static_cast<std::uint32_t>(std::lround(std::clamp(share, 0.0f, 1.0f) * 255.0f));
                };
                g.flags = of_255(p.cover);
                const auto put = [&](std::size_t step) {
                    if (!seen) {
                        ++selected.off_screen[step];
                        return;
                    }
                    lawn_[step].push_back(g);
                    ++lawn_count;
                };
                const std::size_t step = lawn_step(past);
                const float height = g.size.y;
                put(step);
                // Steep ground, and round the player as the camera zooms out: the patch again with other blades, the
                // last time with a share of them. A slope's stand whole out to Slope Fade Distance.
                const float layers = lawn_slope_layers(p.slope, look_.thicken, tuning_.slope_start);
                const float fill = lawn_fill_layers(off, zoom_, look_.fill * fill_share_,
                                                    tuning_.fill_per_zoom, tuning_.fill_zoom);
                if (layers <= 0.0f && fill <= 0.0f) continue;
                const auto again = [&](float times, bool filling, float tall) {
                    if (tall <= 0.0f) return;
                    g.size.y = tall;
                    for (std::uint32_t k = 0; static_cast<float>(k) < times && count + lawn_count < capacity; ++k) {
                        const std::uint32_t blades =
                            of_255(lawn_layer_cover(p.cover) * std::min(times - static_cast<float>(k), 1.0f));
                        if (blades == 0) break;
                        g.flags = blades | lawn_layer_bits(filling ? k : k + 1, filling);
                        put(step);
                    }
                };
                const float whole = lawn_layer_fade(off, slope_fade_, tuning_.slope_fade_band);
                again(layers, false, height * (1.0f - fade_.amount * (1.0f - whole)));
                again(fill, true, height * lawn_layer_fade(past));
                continue;
            }
            if (dist2 > reach2) continue;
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
            // Into the ground at the edge of the reach.
            float fade = flora_edge_fade(std::sqrt(dist2), reach, fade_);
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
    ff.player = glm::vec4(from_, 0.0f);
    return ff;
}

FloraPush FloraSelection::push(const glm::mat4& view_proj, double seconds, double seconds_before) const {
    // The clock wraps: across the wrap the last frame's time is taken as this frame's (no motion for that frame).
    const double wrapped = std::fmod(seconds, 4096.0);
    const double before = std::fmod(seconds_before, 4096.0) <= wrapped ? std::fmod(seconds_before, 4096.0) : wrapped;
    return FloraPush{view_proj, glm::vec4(static_cast<float>(wrapped), static_cast<float>(before), tuning_.far_widening,
                                           tuning_.slope_start),
                     glm::vec4(0.0f), glm::vec4(curve_, look_.lean),
                     glm::vec4(static_cast<float>(lawn_lod_blades(0, density_)),
                               static_cast<float>(lawn_lod_blades(1, density_)),
                               static_cast<float>(lawn_lod_blades(2, density_)),
                               look_.face + (zone_.native_world ? kNativeLawn : 0.0f))};
}

LawnLod FloraSelection::lawn_draw_of(std::size_t step, bool same_eye) const {
    return {lawn_draw_blades(step, density_, same_eye), kLawnLods[lawn_lod(lawn_step_start(step))].segments};
}

float FloraSelection::lawn_widest() const {
    // lawn.vert's width where fewest blades stand.
    const float widest = std::lerp(kLawnBladeWidth, lawn_blade_width(kLawnMid, density_), tuning_.far_widening);
    return widest * tuning_.blade_width / assets::kLawnCell;
}

FloraStats FloraSelection::stats(const Selected& picked, bool same_eye, const rhi::FloraCounts& tested) const {
    FloraStats out;
    out.plants = picked.plants;
    out.tested = tested.count != 0;
    const auto add = [](FloraStats::Row& row, std::uint32_t squares, std::uint32_t vertices) {
        row.squares += squares;
        row.triangles += std::uint64_t{squares} * (vertices / 3);
    };
    for (std::size_t k = 0; k < kLawnStepCount; ++k) {
        const std::uint32_t vertices = lawn_draw_of(k, same_eye).vertices();
        add(out.off_screen, picked.off_screen[k], vertices);
        if (!out.tested) add(out.drawn, picked.lawn_count[k], vertices);
    }
    for (std::uint32_t i = 0; i < tested.count; ++i) {
        const auto& d = tested.draws[i];
        const std::uint32_t kept = std::min(d.kept, d.asked);
        add(out.drawn, kept, d.vertices);
        add(out.hidden, d.asked - kept, d.vertices);
    }
    return out;
}

glm::vec4 FloraSelection::lawn_push_lod(const LawnLod& lod, float blade_width) {
    return {static_cast<float>(lod.blades), static_cast<float>(lod.segments), assets::kLawnCell,
            kLawnBladeWidth * blade_width};
}

} // namespace hailstone::render
