#include "render/flora_rules.h"

#include <algorithm>
#include <cmath>

#include "assets/zone_flora.h"

namespace hailstone::render {

float flora_keep(float d) {
    if (d <= kFloraReach) return 1.0f;
    const float r = kFloraReach / d;
    return r * r;
}

float flora_coverage(float keep, float rank) {
    // Spread each plant's removal over the final fifth of its own retention band.
    const float t = std::clamp((keep - rank) / std::max(0.00001f, 0.2f * (1.0f - rank)), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

namespace {
float smooth(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
} // namespace

std::uint32_t lawn_lod_blades(std::size_t k, float density) {
    if (k >= kLawnLods.size()) return 0;
    const float share = std::isnan(density) ? 1.0f : std::clamp(density, kMinGrassDensity, kMaxGrassDensity);
    const float n = static_cast<float>(kLawnLods[k].blades) * share;
    return std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(n)));
}

// lawn.vert's lawn_blades, line for line (the push block's counts are lawn_lod_blades').
float lawn_blades(float d, float density) {
    const auto n0 = static_cast<float>(lawn_lod_blades(0, density)), n1 = static_cast<float>(lawn_lod_blades(1, density)),
               n2 = static_cast<float>(lawn_lod_blades(2, density));
    if (!(d > kLawnFull)) return n0;
    if (d <= kLawnNear) return n0 + (n1 - n0) * smooth(kLawnFull, kLawnNear, d);
    if (d <= kLawnMid) return n1 + (n2 - n1) * smooth(kLawnNear, kLawnMid, d);
    return n2;
}

float lawn_blade_width(float d, float density) {
    return kLawnBladeWidth * std::sqrt(static_cast<float>(lawn_lod_blades(0, density)) / lawn_blades(d, density));
}

std::size_t lawn_lod(float d) { return d < kLawnNear ? 0 : d < kLawnMid ? 1 : 2; }

std::size_t lawn_step(float d) {
    std::size_t step = 0;
    while (step < kLawnSteps.size() && !(d < kLawnSteps[step])) ++step;
    return step;
}

float lawn_step_start(std::size_t step) { return step == 0 ? 0.0f : kLawnSteps[step - 1]; }

std::uint32_t lawn_step_blades(std::size_t step, float density) {
    if (step >= kLawnStepCount) return 0;
    const float start = lawn_step_start(step);
    // A hundredth of a blade to spare: the shader's sum of the same distance may differ in the last bit.
    constexpr float kSpare = 0.01f;
    const auto standing = static_cast<std::uint32_t>(std::ceil(lawn_blades(start, density) + kSpare));
    return std::min(lawn_lod_blades(lawn_lod(start), density), standing);
}

std::uint32_t lawn_draw_blades(std::size_t step, float density, bool same_eye) {
    if (step >= kLawnStepCount) return 0;
    return same_eye ? lawn_step_blades(step, density) : lawn_lod_blades(lawn_lod(lawn_step_start(step)), density);
}

float lawn_patch_fade(std::uint32_t patch_stride, float d) {
    const float gone = patch_stride >= 4 ? -1.0f : patch_stride >= 2 ? kFloraReach * 2.0f : kFloraReach;
    if (gone < 0.0f) return 1.0f;
    return 1.0f - smooth(gone - kLawnStrideBand, gone, d);
}

float lawn_patch_side(std::uint32_t patch_stride, float d) {
    float side = 1.0f;
    if (patch_stride >= 2) side += smooth(kFloraReach - kLawnStrideBand, kFloraReach, d);
    if (patch_stride >= 4) side += 2.0f * smooth(kFloraReach * 2.0f - kLawnStrideBand, kFloraReach * 2.0f, d);
    return side * assets::kLawnCell;
}

Box lawn_patch_bounds(const assets::FloraInstance& patch, float side, float width) {
    // lawn.vert spreads roots over the square on the ground's plane. A blade grows to 110% of its
    // height and bends by at most that far. Allow its full width at the widest random scale and a
    // little slack for rounding at the edge of the view. Neither distance fade can enlarge a blade.
    const float height = 1.1f * patch.height;
    const float xy = 0.5f * side + height + 1.2f * width * (side / assets::kLawnCell) + 0.1f;
    const float z = 0.5f * side * (std::abs(patch.slope.x) + std::abs(patch.slope.y)) + height + 0.1f;
    const glm::vec3 extent(xy, xy, z);
    return {patch.position - extent, patch.position + extent};
}

std::uint32_t lawn_stride(float d) {
    if (!(d > kFloraReach)) return 1;
    return d > kFloraReach * 2.0f ? 4 : 2;
}

std::uint32_t lawn_patch_stride(glm::vec2 p) {
    const auto cx = static_cast<std::int64_t>(std::floor(p.x / assets::kLawnCell));
    const auto cy = static_cast<std::int64_t>(std::floor(p.y / assets::kLawnCell));
    if ((cx & 3) == 0 && (cy & 3) == 0) return 4; // two's complement: & 3 is the remainder of 4 for negatives too
    if ((cx & 1) == 0 && (cy & 1) == 0) return 2;
    return 1;
}

} // namespace hailstone::render
