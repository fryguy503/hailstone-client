#include "render/portable_effects.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "assets/sky.h"
#include "render/atmosphere.h"
#include "render/camera.h"
#include "render/clouds.h"
#include "render/contact_sun.h"
#include "render/horizon.h"
#include "render/portable_zone.h"
#include "render/post_settings.h"
#include "render/scene_lighting.h"
#include "render/scene_options.h"
#include "render/shadows.h"
#include "render/weather_look.h"
#include "render/zone_build.h"

namespace hailstone::render {
namespace {

bool solid(const rhi::Draw& d) {
    return d.blend == rhi::Blend::Opaque || d.blend == rhi::Blend::Cutout;
}

// Whether `next` draws on from where `before` ends, both opaque and otherwise alike but for the picture.
bool joins(const rhi::Draw& before, const rhi::Draw& next) {
    return before.blend == rhi::Blend::Opaque && next.blend == rhi::Blend::Opaque &&
           before.vertices.id == next.vertices.id && before.indices.id == next.indices.id &&
           before.vertex_offset == next.vertex_offset &&
           std::uint64_t{before.first_index} + before.index_count == next.first_index &&
           std::equal(std::begin(before.transform), std::end(before.transform), std::begin(next.transform)) &&
           std::equal(std::begin(before.light), std::end(before.light), std::begin(next.light));
}

// Remap the scissor (bottom left origin) to full clip space. The cascade's
// projection covers a larger sphere. Only texels in this rectangle can be
// written. Keep an extra texel around the edges for rounding.
Frustum shadow_volume(const glm::mat4& view, const ShadowRect& clip, std::uint32_t tile) {
    const auto size = static_cast<float>(tile);
    const glm::vec2 origin = glm::vec2(clip.x, clip.y) - 1.0f;
    const glm::vec2 extent = glm::vec2(clip.width, clip.height) + 2.0f;
    const glm::vec2 offset = (size - 2.0f * origin) / extent - 1.0f;
    auto crop = glm::mat4(1.0f);
    crop[0][0] = size / extent.x;
    crop[1][1] = size / extent.y;
    crop[3] = glm::vec4(offset, 0.0f, 1.0f);
    return frustum_from(crop * view);
}

} // namespace

void PortableEffects::set_zone_post_effects(const std::array<float, 6>& levels, std::uint32_t tint) {
    zone_effects_ = pack_zone_post_effects(levels, tint);
}

void PortableEffects::set_land(const std::shared_ptr<const HorizonBuild>& land) {
    if (land == land_) return;
    land_ = land;
    zone_fog_field_ = land ? zone_fog_field(land->field) : ZoneFogField{};
    zone_fog_shape_ = zone_fog_shape(zone_fog_field_);
    ++zone_fog_.revision;
}

void PortableEffects::prepare_sky(const PortableSkyFrame& frame, const PortableZone& zone, const FlyCamera& camera,
                                  int width, int height, double seconds, bool shade, bool mask,
                                  const glm::vec3& haze, const Daylight& sky, float storm) {
    // SkyRenderer::has_atmosphere selects the normal, desert and cottony skies.
    if ((frame.index != 1 && frame.index != 2 && frame.index != 4) || !(frame.far_plane > camera.near_plane)) {
        clouds_ = {};
        return;
    }
    const auto write = [](float* out, const glm::vec4& v) { std::copy_n(glm::value_ptr(v), 4, out); };
    auto& c = effects_.clouds;
    // The sky and the cloud march use the same unjittered reverse-Z rays as
    // atmosphere.frag and clouds.comp, even on a standard-depth scene.
    const auto view = camera.view();
    const auto sky_vp = camera.projection(width, height, frame.far_plane) * glm::mat4(glm::mat3(view));
    const auto inverse = glm::inverse(sky_vp);
    std::copy_n(glm::value_ptr(inverse), 16, c.inverse_view_proj);
    const float heading = assets::sky_sweep_heading(frame.hour) + 256.0f;
    constexpr float turn = 2.0f * std::numbers::pi_v<float>;
    const float stamp = static_cast<float>(std::fmod(seconds, 1024.0));
    write(c.atmosphere[0], {sky.to_sun, frame.index == 2 ? 2.5f : 1.0f});
    write(c.atmosphere[1], {stamp, -heading * turn / 512.0f, storm, frame.flash});
    write(c.atmosphere[2], {haze, 1.0f + std::clamp(frame.aurora, 0.0f, 1.0f)});
    write(c.atmosphere[3], {sky.to_moon, sky.blood_moon});
    if (frame.skyline) {
        // Match SkyRenderer::draw's ColorBlock followed by both ranges.
        static_assert(assets::kSkyColors == 18 && sizeof(HorizonSkyline::samples) == 768 * 16);
        const auto& rings = *frame.skyline;
        const float level = assets::sky_level(frame.hour);
        for (int i = 0; i < assets::kSkyColors; ++i)
            write(skyline_ + i * 4, {assets::sky_color(level, i), 1.0f});
        const float cycle = stamp * (turn / 1024.0f);
        const auto visibility = horizon_visibility(rings, camera.position, frame.haze_length, storm);
        write(skyline_ + 18 * 4, {std::cos(cycle * 8), std::sin(cycle * 8), 0.28f * std::sin(cycle * 3),
                                  storm * horizon_visibility(rings, camera.position, frame.haze_length, 0.0f)});
        write(skyline_ + 19 * 4, visibility > 0 ? glm::vec4((camera.position - rings.center) / rings.radius, visibility)
                                                : glm::vec4(0));
        std::memcpy(skyline_ + 20 * 4, rings.samples.data(), sizeof(rings.samples));
        effects_.skyline = skyline_;
    }
    if (!frame.volumetric_clouds) {
        clouds_ = {};
        return;
    }
    // Match post_plan's rounded scene dimensions before halving, rounding
    // up, for the cloud image. Temporal AA and cloud history are independent.
    const auto pixels = [&](int n) { return scene_pixels(static_cast<std::uint32_t>(n)); };
    const auto extent = cloud_extent(pixels(width), pixels(height));
    auto& last = clouds_;
    if (last.zone != &zone || last.index != frame.index || seconds < last.seconds) last = {};
    const auto dt = last.seconds < 0.0 ? 0.0f : static_cast<float>(seconds - last.seconds);
    const auto wind = glm::mod(last.key.wind + cloud_wind_step(dt, storm), glm::vec2(600.0f));
    const CloudHistoryKey key{sky.to_light, storm, wind};
    const bool reset = !last.frame || last.extent != extent || camera_cut(last.view, view) ||
                       cloud_history_stale(last.key, key);
    const auto cover = cloud_cover(frame.index, storm);
    std::copy_n(glm::value_ptr(reset ? sky_vp : last.sky_vp), 16, c.last_view_proj);
    write(c.to_light, {sky.to_light, 0.0f});
    write(c.light, {sky.light, cover.darkness});
    write(c.ambient, {sky.sky, cover.coverage});
    write(c.params, {cover.density, cover.type, static_cast<float>(std::fmod(seconds, 4096.0)),
                     static_cast<float>(last.frame % 64)});
    write(c.wind, {wind, static_cast<float>(cloud_update_slot(last.frame)), reset ? 1.0f : 0.0f});
    c.extent[0] = static_cast<std::int32_t>(extent.x);
    c.extent[1] = static_cast<std::int32_t>(extent.y);
    c.extent[2] = shade ? 128 : 0;
    c.extent[3] = mask ? 1 : 0;
    last = {&zone, frame.index, seconds, last.frame + 1, extent, view, sky_vp, key};
}

const rhi::Effects* PortableEffects::compose(
    std::vector<rhi::Draw>& scene, PortableZone& zone, std::size_t first_instance,
    const FlyCamera& camera, const glm::mat4& projection, int width, int height, double seconds,
    const SceneOptions& options, const SceneLighting& light, const ColorGrade& grade,
    const Daylight& sky, float storm, PortableSkyFrame atmosphere, bool actor_casters,
    std::span<const rhi::Draw> faded_casters) {
    effects_ = {};
    atlas_shadows_.reset();
    shadow_view_count_ = 0;
    mirror_view_.reset();
    passes_.clear();
    auto put = [&](int i, const glm::vec4& value) { std::copy_n(glm::value_ptr(value), 4, effects_.data[i]); };
    auto matrix = [&](int i, const glm::mat4& m) {
        const auto rows = glm::transpose(m);
        for (int j = 0; j < 4; ++j) put(i + j, rows[j]);
    };
    const auto ms = static_cast<std::uint64_t>(std::max(0.0, seconds) * 1000.0);
    const auto stamp = static_cast<float>(std::fmod(seconds, 1024.0));
    // Each cascade as Vulkan's (VkContext::sun_shadow_map_size), at most half the module's largest atlas.
    const auto tile = atlas_tile(options.shadow_size);
    const auto view_matrix = camera.view();
    const auto vp = projection * view_matrix;
    effects_.render_scale = std::clamp(options.render_scale, kMinRenderScale, 1.0f);
    // The clouds marched only where sky shows, over the zone's depth pre-pass, as Vulkan's: the module asks of its
    // depth runs that the pre-pass is drawn.
    const bool cloud_mask = cloud_mask_usable(options.depth_prepass && cloud_mask_allowed_,
                                              std::max(options.msaa, 1u), options.quality.atmosphere);
    prepare_sky(atmosphere, zone, camera, width, height, seconds, options.quality.atmosphere, cloud_mask,
                glm::vec3(light.haze_color), sky, storm);
    effects_.sharpness = std::clamp(options.sharpness, 0.0f, 1.0f);
    effects_.dither = options.dither ? 1u : 0u;
    effects_.smaa = static_cast<std::uint32_t>(smaa_running(options.smaa, options.msaa, options.upscaler));
    if (options.upscaler != Upscaler::Fsr1) {
        effects_.temporal = 1;
        if (previous_zone_ != &zone || camera_cut(previous_view_, view_matrix)) {
            phase_ = 0;
            effects_.reset_history = 1;
        }
        const auto jitter = jitter_offset(phase_++, jitter_phases(effects_.render_scale));
        const auto motion = effects_.reset_history ? glm::mat4(1.0f) :
            reprojection(previous_view_, previous_projection_, view_matrix, projection);
        std::copy_n(glm::value_ptr(jitter), 2, effects_.jitter);
        std::copy_n(glm::value_ptr(motion), 16, effects_.reprojection);
        previous_zone_ = &zone;
        previous_view_ = view_matrix;
        previous_projection_ = projection;
    } else {
        previous_zone_ = nullptr;
    }
    const auto plane = zone.water_height(vp, camera.position);
    const auto zone_effects = std::exchange(zone_effects_, glm::uvec4(0));
    const auto weather_bloom = static_cast<float>(zone_effects.w) / 255.0f;
    if (options.modern_lighting && atmosphere.far_plane > camera.near_plane) {
        auto& p = effects_.post;
        const auto use = scene_target_use(options);
        const auto ao = camera.ao_view(width, height, atmosphere.far_plane);
        const float n = ao.near_plane, f = ao.far_plane;
        const auto write = [](float* out, const glm::vec4& v) { std::copy_n(glm::value_ptr(v), 4, out); };
        p.exposure = std::exp2(options.exposure);
        p.tonemap = static_cast<std::uint32_t>(options.tonemap);
        p.flags = kPostEncodeOutput | (options.dither ? kPostDither : 0u) | (use.ao ? kPostAo : 0u) |
                  (use.ao_half ? kPostAoHalf : 0u) | (options.distance_blur ? kPostBlur : 0u);
        if (options.ao_test.term && !effects_.temporal)
            p.flags = (p.flags & (kPostEncodeOutput | kPostAo | kPostAoHalf)) | kPostAoTerm;
        // depth.z is unused: the post passes apply the AO by the share in the scene's alpha.
        write(p.depth, {n / (f - n), f * n / (f - n), 0.0f, f});
        const float haze_length = light.haze.x > 0.0f ? 1.0f / light.haze.x : 0.0f;
        write(p.ao, {ao.tan_half_x, ao.tan_half_y, ao.radius, ao_fade_end(haze_length, atmosphere.far_plane)});
        p.horizons = options.quality.horizons ? 1u : 0u;
        write(p.grade, {options.brightness, options.contrast, std::max(options.gamma, 0.1f),
                        std::max(std::min(options.bloom, 1.0f) * 0.08f, weather_bloom * 0.25f)});
        write(p.mood, options.color_grade ? glm::vec4(grade.tint, grade.saturation) : glm::vec4(1));
        std::copy_n(glm::value_ptr(zone_effects), 4, p.zone_effects);
        if (options.quality.indirect) {
            p.flags |= kPostLightingPlus;
            write(p.offset, {0, 0, ao.tan_half_x, ao.tan_half_y});
        }
        if (atmosphere.shafts) {
            auto shafts = sun_shafts_for(vp, sky.to_sun, sky.light * 0.35f);
            shafts.strength *= 1.0f - storm;
            if (shafts.strength > 0) {
                write(p.sun, {shafts.uv, shafts.strength, 0});
                write(p.sun_color, {shafts.color, 0});
            }
        }
        // The contact shadows' ray, towards the sun or moon whether or not it is in view. After the shafts, which
        // write the whole colour.
        if (options.quality.indirect && atmosphere.shafts && sky.light != glm::vec3(0.0f))
            p.sun_color[3] = pack_contact_sun(glm::mat3(view_matrix) * sky.to_sun);
        if (options.quality.world_light) p.sun[3] = 1.0f;
        if (atmosphere.edge_fog && zone_fog_field_.valid()) {
            const auto pushes = zone_fog_pushes(
                zone_fog_shape_, zone_fog_view(zone_fog_field_, camera.view(), camera.position, light, seconds),
                {ao.tan_half_x, ao.tan_half_y}, {p.depth[0], p.depth[1]}, f);
            zone_fog_.field = zone_fog_field_.texels.data();
            zone_fog_.width = static_cast<std::uint32_t>(zone_fog_field_.nx);
            zone_fog_.height = static_cast<std::uint32_t>(zone_fog_field_.ny);
            static_assert(sizeof(zone_fog_.march) == sizeof(pushes.march));
            std::memcpy(zone_fog_.march, &pushes.march, sizeof(pushes.march));
            write(zone_fog_.over, pushes.over);
            effects_.zone_fog = &zone_fog_;
        }
    }

    // World geometry is culled again from each pass's viewpoint. Reuse the
    // posed buffers of visible actors and props without another skin or upload.
    auto instances = [&](const glm::mat4& view, const Frustum* shadow) {
        const auto first_pass = passes_.size();
        for (auto i = std::min(first_instance, scene.size()); i < scene.size() + faded_casters.size(); ++i) {
            const auto& draw = i < scene.size() ? scene[i] : faded_casters[i - scene.size()];
            if (!solid(draw)) continue;
            auto& d = passes_.emplace_back(draw);
            glm::mat4 model(1.0f);
            if (d.light[15] == 10.0f) {
                for (int j = 0; j < 3; ++j)
                    for (int k = 0; k < 4; ++k) model[k][j] = d.light[j * 4 + k];
            }
            const auto transform = view * model;
            std::copy_n(glm::value_ptr(transform), 16, d.transform);
            if (!shadow) d.light[15] += 16.0f;
            // A shadow reads no picture of an opaque draw, so neighbours that carry on in the same buffers (a crowd's
            // batches, PortableActors) are one.
            if (shadow && passes_.size() > first_pass + 1) {
                auto& before = passes_[passes_.size() - 2];
                if (joins(before, d)) {
                    before.index_count += d.index_count;
                    passes_.pop_back();
                }
            }
        }
    };
    for (auto& d : scene)
        if (d.light[15] == 0.0f) d.light[15] = d.blend == rhi::Blend::Additive ? 6.0f : 1.0f;
    if (tile && glm::vec3(light.light) != glm::vec3(0.0f)) {
        // Match the full renderer's frustum splits and texel snapping. Pack its
        // four layers into a single atlas (in the module's depth format: 16-bit with Direct3D 12 where the device
        // filters it), top row first on every device.
        static_assert(kShadowCascades == 4);
        const auto view = camera.shadow_camera(width, height);
        const float far_plane = projection[2][2] < -1.0f ? projection[3][2] / (1.0f + projection[2][2])
                                                        : kShadowDistance;
        // What stands in each kept view, as the Vulkan renderer's SunShadows::plan asks it (without its characters
        // drawn over the kept maps: a character makes its cascades busy). Busy before the first drawing, without a
        // query, and with a posed instance among the draws (where it stands is not known here). The objects are asked
        // about then too: a number made up for such a frame would count as a change to them when the instance leaves.
        const bool instance_casters = !faded_casters.empty() || std::any_of(scene.begin() + static_cast<std::ptrdiff_t>(
                                                      std::min(first_instance, scene.size())),
                                                  scene.end(), [](const rhi::Draw& d) { return solid(d); });
        const auto stands = [&](const glm::mat4& kept) {
            if (!shadow_casters_) return ShadowCasters{ShadowMotion::Busy, 0};
            ShadowCasters now = shadow_casters_(frustum_from(kept));
            if (instance_casters) now.motion = ShadowMotion::Busy;
            return now;
        };
        std::array<ShadowCasters, kShadowCascades> casters;
        casters.fill({ShadowMotion::Busy, 0});
        if (shadow_cache_.enabled() && shadow_cache_.valid())
            for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
                const auto now = stands(shadow_cache_.kept_view(c));
                const bool unsettled = shadow_settle_[c].step(now.still);
                casters[c] = {unsettled ? ShadowMotion::Busy : now.motion, now.still};
            }
        auto maps = fit_shadow_cascades(view, light.to_light, std::min(kShadowDistance, far_plane),
                                        kShadowCasterReach, tile, shadow_cache_.padding(), shadow_cache_.room(casters));
        // A kept one has the view its quarter was drawn with.
        const std::uint64_t contents =
            (std::uint64_t{reinterpret_cast<std::uintptr_t>(&zone)} * 1099511628211ull) ^ shadow_contents_;
        // The wind sets a swaying cascade's pace, counted in seconds (the scene clock's step since the last frame;
        // none on a jump, which leaves the average as it was), as SunShadows::plan gives it.
        const double step = shadow_seconds_ >= 0.0 ? seconds - shadow_seconds_ : 0.0;
        shadow_seconds_ = seconds;
        const float frame_dt = step > 0.0 && step < 1.0 ? static_cast<float>(step) : 0.0f;
        const auto drawn = shadow_cache_.plan(maps, light.to_light, tile, contents, casters, light.wind.z, frame_dt);
        if (shadow_cache_.enabled())
            for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
                if (!(drawn & (1u << c))) continue;
                // Drawn with a new view: what stands in it now, which is no change.
                const auto now = stands(shadow_cache_.kept_view(c));
                shadow_settle_[c].redrawn(now.still);
                const bool unsettled = shadow_settle_[c].unsettled();
                shadow_cache_.note_drawn(c, {unsettled ? ShadowMotion::Busy : now.motion, now.still});
            }
        effects_.shadow_keep = shadow_cache_.enabled() ? ~drawn & ((1u << kShadowCascades) - 1u) : 0u;
        put(10, maps.splits);
        put(11, maps.texel_world);
        put(12, {view.forward, 0.0f});
        for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
            const auto& shadow = maps.view_proj[c];
            const auto rows = glm::transpose(shadow);
            const int index = static_cast<int>(c);
            for (int j = 0; j < 3; ++j) put(52 + index * 3 + j, rows[j]);
            effects_.data[13][c] = maps.texel_world[index] * glm::length(glm::vec3(rows[2]));
            const auto& clip = maps.scissor[c];
            if (!clip.width || !clip.height || !(drawn & (1u << c))) continue;
            const auto first = passes_.size();
            zone.append(passes_, shadow, camera.position, ms, ScenePass::Shadow);
            const auto volume = shadow_volume(shadow, clip, tile);
            instances(shadow, &volume);
            const auto x = c % 2, y = c / 2;
            // Keep the unscaled projection for culling, then move clip XY into
            // the tile. The source cascade scissor counts Y from the bottom.
            const auto into_tile = [&](float* transform) {
                for (int j = 0; j < 16; j += 4) {
                    const float w = transform[j + 3];
                    transform[j] = 0.5f * (transform[j] + (x ? w : -w));
                    transform[j + 1] = 0.5f * (transform[j + 1] + (y ? -w : w));
                }
            };
            for (auto i = first; i < passes_.size(); ++i) {
                auto& d = passes_[i];
                d.x = x * tile + clip.x;
                d.y = (y + 1) * tile - clip.y - clip.height;
                d.width = clip.width;
                d.height = clip.height;
                into_tile(d.transform);
            }
            // The characters' casters, drawn by the module with the same matrix and scissor (rhi::ActorCascade).
            auto& caster = shadow_views_[shadow_view_count_++];
            caster.cull = shadow;
            caster.view_proj = shadow;
            into_tile(glm::value_ptr(caster.view_proj));
            caster.x = x * tile + clip.x;
            caster.y = (y + 1) * tile - clip.y - clip.height;
            caster.width = clip.width;
            caster.height = clip.height;
            caster.cascade = c;
        }
        effects_.shadow_count = static_cast<std::uint32_t>(passes_.size());
        if (effects_.shadow_count || effects_.shadow_keep || (actor_casters && shadow_view_count_)) {
            effects_.shadow_size = 2 * tile;
            atlas_shadows_ = AtlasShadows{maps, tile, camera.position, view.forward};
        }
    }
    // No atlas this frame: what it held is not what the next frame's cascades would keep.
    if (!atlas_shadows_) {
        shadow_cache_.invalidate();
        effects_.shadow_keep = 0;
    }
    if (plane && options.quality.reflections) {
        auto reflection = glm::mat4(1.0f);
        reflection[2][2] = -1.0f;
        reflection[3][2] = 2.0f * *plane;
        const auto mirror = vp * reflection;
        const auto eye = glm::vec3(reflection * glm::vec4(camera.position, 1.0f));
        for (const auto& d : scene) {
            if (d.light[15] != 7.0f && d.light[15] != 8.0f) continue;
            auto& background = passes_.emplace_back(d);
            for (int i = 8; i < 12; ++i) background.transform[i] *= -1;
            background.light[15] += 16.0f;
        }
        zone.append(passes_, mirror, eye, ms, ScenePass::Reflection);
        // Even an empty-looking mirror can supply its clear colour to water.
        instances(mirror, nullptr);
        // The fires' flames (PortableFx's draw, surface 11) from the mirrored view, as Vulkan's
        // FireRenderer::draw_reflection, where the module draws the zone and so the mirror the water reads (zone.frag,
        // its light a quarter): it draws them last there, cut at the water. Their quads turn about the vertical towards
        // the eye, the same way round as towards the mirrored one.
        if (zone.draws_itself())
            for (const auto& d : scene) {
                if (d.light[15] != 11.0f) continue;
                auto& flame = passes_.emplace_back(d);
                std::copy_n(glm::value_ptr(mirror), 16, flame.transform);
                flame.light[15] += 16.0f;
            }
        effects_.reflection_count = static_cast<std::uint32_t>(passes_.size()) - effects_.shadow_count;
        matrix(14, mirror);
        // The module draws the characters' and the zone's reflections into it too (rhi::Actors::mirror, Zone::mirror),
        // with or without the world's reflected draws.
        mirror_view_ = MirrorView{mirror, *plane};
    }

    // Uniform indices match shaders/rhi_shared.glsl. Always clear the enable
    // bits when a culled pass has no draws, even if a previous target exists.
    put(0, {camera.position, stamp});
    put(1, {glm::vec3(light.to_light), effects_.shadow_size ? 1.0f / static_cast<float>(effects_.shadow_size) : 0.0f});
    put(2, {glm::vec3(light.light), light.sky.w});
    put(3, light.sky);
    put(4, {glm::vec3(light.ground), light.time.z});
    put(5, {glm::vec3(light.haze_color), light.haze.z > 0 ? light.haze.x : 0.0f});
    put(6, {plane.value_or(0.0f), effects_.reflection_count ? 1.0f : 0.0f, light.weather.x, light.weather.y});
    put(7, {1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height),
            std::exp2(options.exposure), std::max(options.bloom, weather_bloom)});
    put(8, {options.brightness, options.contrast, 1.0f / std::max(0.1f, options.gamma),
            static_cast<float>(options.tonemap)});
    const int count = static_cast<int>(std::clamp(light.params.y, 0.0f, 13.0f));
    const bool aa = options.msaa > 1 || options.smaa != SmaaPreset::Off;
    put(9, {static_cast<float>(count), aa ? 1.0f : 0.0f, light.carried.x, light.carried.y});
    put(18, {glm::vec3(light.special_ambient), light.params.w});
    put(19, {glm::vec3(light.vision), light.haze.w * 0.25f});
    put(20, options.color_grade ? glm::vec4(grade.tint, grade.saturation) : glm::vec4(1.0f));
    put(21, light.haze);
    for (int i = 0; i < count; ++i) {
        const auto& lamp = light.lights[static_cast<std::size_t>(i)];
        put(22 + 2 * i, lamp.position_radius);
        const auto rgb = glm::vec3(lamp.color);
        const float y = glm::dot(rgb, glm::vec3(0.2126f, 0.7152f, 0.0722f));
        const auto kept = rgb * (linear_color(glm::vec3(y)).x / std::max(0.0001f, y));
        put(23 + 2 * i, {glm::mix(linear_color(rgb), kept, 0.7f) * 2.5f, 0.0f});
    }

    put(48, {projection[2][2], projection[3][2], options.ambient_occlusion ? options.ao_strength : 0.0f,
             options.distance_blur ? 1.0f : 0.0f});
    put(49, {sky.to_sun, storm});
    put(50, {sky.to_moon, sky.blood_moon});
    put(51, {view_matrix[2][0] / projection[0][0], view_matrix[2][1] / projection[1][1], -view_matrix[2][2],
             plane ? 1.0f : 0.0f});
    // Sky first. Opaque actors and foliage must cover each other before
    // translucent water, precipitation and particle effects are composited.
    auto early = [](const rhi::Draw& d) {
        return solid(d) || d.light[15] == 7.0f || d.light[15] == 8.0f;
    };
    order_.assign(scene.size(), 0);
    for (std::size_t i = 0; i < scene.size(); ++i)
        if (early(scene[i])) {
            order_[i] = static_cast<std::uint32_t>(passes_.size());
            passes_.push_back(scene[i]);
        }
    blended_begin_ = static_cast<std::uint32_t>(passes_.size());
    for (std::size_t i = 0; i < scene.size(); ++i)
        if (!early(scene[i])) {
            order_[i] = static_cast<std::uint32_t>(passes_.size());
            passes_.push_back(scene[i]);
        }
    scene.swap(passes_);
    return &effects_;
}

void PortableEffects::keep_shadows(bool on, std::uint64_t contents, CasterQuery casters) {
    shadow_cache_.set_enabled(on);
    shadow_contents_ = contents;
    shadow_casters_ = std::move(casters);
}

std::uint32_t PortableEffects::composed_before(std::size_t index) const {
    std::uint32_t at = prefix();
    for (std::size_t i = 0; i < std::min(index, order_.size()); ++i)
        if (order_[i] < blended_begin_) ++at;
    return at;
}

void PortableEffects::atlas_shadows(SceneLighting& lighting) const {
    if (!atlas_shadows_) {
        lighting.shadow_params = glm::vec4(0.0f);
        return;
    }
    const auto& a = *atlas_shadows_;
    ShadowCascades cascades = a.cascades;
    for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
        // The quarter's corner (x right, y down), as compose packs the cascades and rhi_shared.glsl's shadowAt reads
        // them: atlas = corner + (0.25, -0.25) * ndc + 0.25, which is (shader's q) * 0.5 + 0.5.
        const glm::vec2 corner(static_cast<float>(c & 1u) * 0.5f, static_cast<float>(c >> 1) * 0.5f);
        glm::mat4 to_atlas(1.0f);
        to_atlas[0][0] = 0.5f;
        to_atlas[1][1] = -0.5f;
        to_atlas[3][0] = 2.0f * corner.x - 0.5f;
        to_atlas[3][1] = 2.0f * corner.y - 0.5f;
        cascades.view_proj[c] = to_atlas * a.cascades.view_proj[c];
    }
    // The daylight fill (render/daylight_fill.h) was applied before compose placed the cascades: its softer shadows stay.
    const float fill = lighting.shadow_params.w;
    set_shadows(lighting, cascades, 2 * a.tile, a.camera, a.forward);
    lighting.shadow_params.w = fill;
}

} // namespace hailstone::render
