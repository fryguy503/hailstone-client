#include "render/portable_effects.h"

#include <algorithm>
#include <cmath>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "render/atmosphere.h"
#include "render/camera.h"
#include "render/portable_zone.h"
#include "render/scene_lighting.h"
#include "render/scene_options.h"
#include "render/shadows.h"

namespace hailstone::render {
namespace {

bool solid(const rhi::Draw& d) {
    return d.blend == rhi::Blend::Opaque || d.blend == rhi::Blend::Cutout;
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

const rhi::Effects* PortableEffects::compose(
    std::vector<rhi::Draw>& scene, PortableZone& zone, std::size_t first_instance,
    const FlyCamera& camera, const glm::mat4& projection, int width, int height, double seconds,
    const SceneOptions& options, const SceneLighting& light, const ColorGrade& grade,
    const Daylight& sky, float storm, std::span<const Box> foliage_bounds) {
    effects_ = {};
    passes_.clear();
    auto put = [&](int i, const glm::vec4& value) { std::copy_n(glm::value_ptr(value), 4, effects_.data[i]); };
    auto matrix = [&](int i, const glm::mat4& m) {
        const auto rows = glm::transpose(m);
        for (int j = 0; j < 4; ++j) put(i + j, rows[j]);
    };
    const auto ms = static_cast<std::uint64_t>(std::max(0.0, seconds) * 1000.0);
    const auto stamp = static_cast<float>(std::fmod(seconds, 1024.0));
    const auto tile = std::min(options.shadow_size, 2048u);
    const auto view_matrix = camera.view();
    const auto vp = projection * view_matrix;
    const auto plane = zone.water_height(vp, camera.position);

    // World geometry is culled again from each pass's viewpoint. Reuse the
    // posed buffers of visible actors and props without another skin or upload.
    auto instances = [&](const glm::mat4& view, const Frustum* shadow) {
        for (auto i = first_instance; i < scene.size(); ++i) {
            if (!solid(scene[i])) continue;
            if (shadow && i - first_instance < foliage_bounds.size() && scene[i].light[15] == 5.0f) {
                // The CPU-expanded mesh includes every blade and plant tip.
                // Allow one world unit of slack at the clip planes.
                const auto& b = foliage_bounds[i - first_instance];
                if (!box_in_frustum(*shadow, {b.min - 1.0f, b.max + 1.0f})) continue;
            }
            auto& d = passes_.emplace_back(scene[i]);
            glm::mat4 model(1.0f);
            if (d.light[15] == 10.0f) {
                for (int j = 0; j < 3; ++j)
                    for (int k = 0; k < 4; ++k) model[k][j] = d.light[j * 4 + k];
            }
            const auto transform = view * model;
            std::copy_n(glm::value_ptr(transform), 16, d.transform);
            if (!shadow) d.light[15] += 16.0f;
        }
    };
    for (auto& d : scene)
        if (d.light[15] == 0.0f) d.light[15] = d.blend == rhi::Blend::Additive ? 6.0f : 1.0f;
    if (tile && glm::vec3(light.light) != glm::vec3(0.0f)) {
        // Match the full renderer's frustum splits and texel snapping. Pack its
        // four layers into a single D32 atlas, top row first on every device.
        static_assert(kShadowCascades == 4);
        const auto view = camera.shadow_camera(width, height);
        const float far_plane = projection[2][2] < -1.0f ? projection[3][2] / (1.0f + projection[2][2])
                                                        : kShadowDistance;
        const auto maps = fit_shadow_cascades(view, light.to_light, std::min(kShadowDistance, far_plane),
                                                       kShadowCasterReach, tile);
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
            if (!clip.width || !clip.height) continue;
            const auto first = passes_.size();
            zone.append(passes_, shadow, camera.position, ms, ScenePass::Shadow);
            const auto volume = shadow_volume(shadow, clip, tile);
            instances(shadow, &volume);
            const auto x = c % 2, y = c / 2;
            // Keep the unscaled projection for culling, then move clip XY into
            // the tile. The source cascade scissor counts Y from the bottom.
            for (auto i = first; i < passes_.size(); ++i) {
                auto& d = passes_[i];
                d.x = x * tile + clip.x;
                d.y = (y + 1) * tile - clip.y - clip.height;
                d.width = clip.width;
                d.height = clip.height;
                for (int j = 0; j < 16; j += 4) {
                    const float w = d.transform[j + 3];
                    d.transform[j] = 0.5f * (d.transform[j] + (x ? w : -w));
                    d.transform[j + 1] = 0.5f * (d.transform[j + 1] + (y ? -w : w));
                }
            }
        }
        effects_.shadow_count = static_cast<std::uint32_t>(passes_.size());
        if (effects_.shadow_count) effects_.shadow_size = 2 * tile;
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
        effects_.reflection_count = static_cast<std::uint32_t>(passes_.size()) - effects_.shadow_count;
        matrix(14, mirror);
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
            std::exp2(options.exposure), options.bloom});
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
    for (const auto& d : scene) if (early(d)) passes_.push_back(d);
    for (const auto& d : scene) if (!early(d)) passes_.push_back(d);
    scene.swap(passes_);
    return &effects_;
}

} // namespace hailstone::render
