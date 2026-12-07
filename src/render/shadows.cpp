#include "render/shadows.h"

#include <algorithm>
#include <cmath>

#include <glm/gtc/matrix_transform.hpp>

namespace hailstone::render {

ShadowCascades fit_shadow_cascades(const ShadowCamera& camera, const glm::vec3& to_light, float distance,
                                   float caster_reach, std::uint32_t map_size,
                                   const std::array<float, kShadowCascades>& padding) {
    ShadowCascades out;
    // The practical split scheme: mostly logarithmic, so the near cascades are small and sharp.
    const float n = std::max(camera.near_plane, 2.0f);
    const float f = std::max(distance, n + 1.0f);
    constexpr float kLambda = 0.8f;
    std::array<float, kShadowCascades + 1> depth{};
    depth[0] = camera.near_plane;
    for (std::uint32_t i = 1; i <= kShadowCascades; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kShadowCascades);
        depth[i] = kLambda * n * std::pow(f / n, t) + (1.0f - kLambda) * (n + (f - n) * t);
    }

    glm::vec3 up = std::abs(to_light.z) > 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(0.0f, 0.0f, 1.0f);
    for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
        // The slice's corners, and the sphere around them (its size does not change as the camera turns).
        auto& corners = out.corners[c];
        std::size_t k = 0;
        for (float d : {depth[c], depth[c + 1]})
            for (float sx : {-1.0f, 1.0f})
                for (float sy : {-1.0f, 1.0f})
                    corners[k++] = camera.position + camera.forward * d + camera.right * (sx * d * camera.tan_half_x) +
                                   camera.up * (sy * d * camera.tan_half_y);
        glm::vec3 center(0.0f);
        for (const auto& p : corners) center += p;
        center /= 8.0f;
        float radius = 0.0f;
        for (const auto& p : corners) radius = std::max(radius, glm::length(p - center));
        radius *= 1.0f + std::max(padding[c], 0.0f);
        radius = std::ceil(radius * 16.0f) / 16.0f;

        float back = radius + caster_reach;
        glm::mat4 view = glm::lookAtRH(center + to_light * back, center, up);
        glm::mat4 proj = glm::orthoRH_ZO(-radius, radius, -radius, radius, 0.0f, back + radius);
        glm::mat4 vp = proj * view;
        // Whole texels: move the projection so the world origin lands on a texel corner.
        glm::vec4 origin = vp * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        float half = static_cast<float>(map_size) * 0.5f;
        glm::vec2 texel(origin.x * half, origin.y * half);
        glm::vec2 offset = (glm::round(texel) - texel) / half;
        glm::mat4 snap = glm::translate(glm::mat4(1.0f), glm::vec3(offset, 0.0f));
        out.view_proj[c] = snap * vp;
        out.splits[static_cast<int>(c)] = depth[c + 1];
        out.texel_world[static_cast<int>(c)] = 2.0f * radius / static_cast<float>(map_size);
    }
    return out;
}

const std::array<float, kShadowCascades>& ShadowCascadeCache::padding() const {
    static constexpr std::array<float, kShadowCascades> kNone{};
    return enabled_ ? kShadowCascadePadding : kNone;
}

void ShadowCascadeCache::set_enabled(bool on) {
    if (on != enabled_) valid_ = false;
    enabled_ = on;
}

std::uint32_t ShadowCascadeCache::plan(ShadowCascades& fitted, const glm::vec3& to_light, std::uint32_t map_size,
                                       std::uint64_t contents) {
    constexpr std::uint32_t kAll = (1u << kShadowCascades) - 1u;
    const std::uint64_t frame = frame_++;
    std::uint32_t draw = kAll;
    if (enabled_ && valid_ && contents == contents_ && map_size == map_size_) {
        draw = 0;
        for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
            const std::uint32_t interval = kShadowCascadeInterval[c];
            // Two far cascades on different frames: cascade c's turn when frame + c is a multiple of its interval.
            bool redraw = interval <= 1 || (frame + c) % interval == 0 || frame - drawn_[c] >= interval;
            // The light moved more than about a quarter of a degree since the map was drawn.
            if (!redraw && glm::dot(to_light, to_light_[c]) < 0.99999f) redraw = true;
            // Every corner of the slice the camera sees now, inside the kept map, short of its edge by the filter's
            // reach (a few texels).
            if (!redraw) {
                const float margin = 4.0f * 2.0f / static_cast<float>(map_size);
                for (const glm::vec3& p : fitted.corners[c]) {
                    const glm::vec4 q = view_proj_[c] * glm::vec4(p, 1.0f);
                    if (std::abs(q.x) > 1.0f - margin || std::abs(q.y) > 1.0f - margin || q.z < 0.0f || q.z > 1.0f) {
                        redraw = true;
                        break;
                    }
                }
            }
            if (redraw) draw |= 1u << c;
        }
    }
    for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
        if (draw & (1u << c)) {
            view_proj_[c] = fitted.view_proj[c];
            to_light_[c] = to_light;
            texel_[c] = fitted.texel_world[static_cast<int>(c)];
            drawn_[c] = frame;
        } else {
            fitted.view_proj[c] = view_proj_[c];
            fitted.texel_world[static_cast<int>(c)] = texel_[c];
        }
    }
    valid_ = true;
    contents_ = contents;
    map_size_ = map_size;
    return draw;
}

} // namespace hailstone::render
