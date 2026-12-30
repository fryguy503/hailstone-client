#include "render/flora_rules.h"

#include <vector>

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

std::uint32_t lawn_lod_blades(std::size_t k, LawnDensity density) {
    if (k >= kLawnLods.size()) return 0;
    const auto blades = [k](float share, float least) {
        share = std::isnan(share) ? 1.0f : std::clamp(share, least, kMaxGrassDensity);
        if (share <= 0.0f) return 0u;
        const float n = static_cast<float>(kLawnLods[k].blades) * share;
        return std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(n)));
    };
    if (k == 0) return blades(density.full, kMinGrassDensity);
    return std::min(lawn_lod_blades(0, density), blades(density.far_off, 0.0f));
}

// lawn_shape.glsl's lawn_standing (the push block's counts are lawn_lod_blades').
float lawn_blades(float d, LawnDensity density) {
    const auto n0 = static_cast<float>(lawn_lod_blades(0, density)), n1 = static_cast<float>(lawn_lod_blades(1, density)),
               n2 = static_cast<float>(lawn_lod_blades(2, density));
    if (!(d > kLawnFull)) return n0;
    if (d <= kLawnNear) return n0 + (n1 - n0) * smooth(kLawnFull, kLawnNear, d);
    if (d <= kLawnMid) return n1 + (n2 - n1) * smooth(kLawnNear, kLawnMid, d);
    return n2;
}

float lawn_length(float d, float full, float far_off) {
    return full + (far_off - full) * smooth(kLawnFull, kLawnNear, d);
}

float lawn_blade_width(float d, LawnDensity density) {
    // lawn_shape.glsl's lawn_widening, line for line.
    const float full = static_cast<float>(lawn_lod_blades(0, density)), shown = lawn_blades(d, density);
    const float usual_full = static_cast<float>(kLawnLods[0].blades), usual = lawn_blades(d);
    return kLawnBladeWidth * std::sqrt(std::min(full / std::max(shown, 1.0f), usual_full / usual));
}

std::size_t lawn_lod(float d) { return d < kLawnNear ? 0 : d < kLawnMid ? 1 : 2; }

std::size_t lawn_step(float d) {
    std::size_t step = 0;
    while (step < kLawnSteps.size() && !(d < kLawnSteps[step])) ++step;
    return step;
}

std::span<const std::uint16_t> lawn_tuft_corners() {
    static const std::vector<std::uint16_t> corners = [] {
        constexpr std::array<std::uint16_t, kTuftCorners> kFirst = {0, 1, 2, 0, 2, 5, 5, 2, 8, 9, 10, 11, 12, 13, 14};
        const std::uint32_t tufts = lawn_lod_blades(0, kMaxGrassDensity);
        std::vector<std::uint16_t> out;
        out.reserve(std::size_t{tufts} * kTuftCorners);
        for (std::uint32_t tuft = 0; tuft < tufts; ++tuft)
            for (const std::uint16_t corner : kFirst)
                out.push_back(static_cast<std::uint16_t>(tuft * kTuftCorners + corner));
        return out;
    }();
    return corners;
}

float lawn_step_start(std::size_t step) { return step == 0 ? 0.0f : kLawnSteps[step - 1]; }

std::uint32_t lawn_step_blades(std::size_t step, LawnDensity density) {
    if (step >= kLawnStepCount) return 0;
    const float start = lawn_step_start(step);
    // A hundredth of a blade to spare: the shader's sum of the same distance may differ in the last bit.
    constexpr float kSpare = 0.01f;
    const auto standing = static_cast<std::uint32_t>(std::ceil(lawn_blades(start, density) + kSpare));
    return std::min(lawn_lod_blades(lawn_lod(start), density), standing);
}

std::uint32_t lawn_draw_blades(std::size_t step, LawnDensity density, bool same_eye) {
    if (step >= kLawnStepCount) return 0;
    return same_eye ? lawn_step_blades(step, density) : lawn_lod_blades(lawn_lod(lawn_step_start(step)), density);
}

// Where the patches of a stride under 2, or under 4, have gone: by kLawnFarStart at the latest, past which a tile keeps
// only the coarser ones (FloraSelection::grow_tile).
static float patches_gone(std::uint32_t patch_stride, float wide_at) {
    return std::min(patch_stride >= 2 ? wide_at * 2.0f : wide_at, kLawnFarStart);
}

float lawn_patch_fade(std::uint32_t patch_stride, float d, float wide_at) {
    if (patch_stride >= 8) return 1.0f;
    if (patch_stride >= 4) return 1.0f - smooth(kLawnFarStart, kLawnFarEnd, d);
    const float gone = patches_gone(patch_stride, wide_at);
    return 1.0f - smooth(gone - kLawnStrideBand, gone, d);
}

float lawn_patch_side(std::uint32_t patch_stride, float d, float wide_at) {
    float side = 1.0f;
    const float two = patches_gone(1, wide_at), four = patches_gone(2, wide_at);
    if (patch_stride >= 2) side += smooth(two - kLawnStrideBand, two, d);
    if (patch_stride >= 4) side += 2.0f * smooth(four - kLawnStrideBand, four, d);
    if (patch_stride >= 8) side += 4.0f * smooth(kLawnFarStart, kLawnFarEnd, d);
    return side * assets::kLawnCell;
}

LawnLookOption lawn_look_option(std::string_view name, LawnLook& look) {
    if (name == "grass_lean") return {&look.lean, -kMaxLawnLean, kMaxLawnLean};
    if (name == "grass_slope_thickness") return {&look.thicken, 0.0f, kMaxLawnThicken};
    if (name == "grass_face") return {&look.face, 0.0f, 1.0f};
    if (name == "grass_fill") return {&look.fill, 0.0f, kMaxLawnFill};
    return {};
}

std::uint32_t lawn_layer_bits(std::uint32_t n, bool fill) {
    return (n & 7u) << 8 | (fill ? 1u << 11 : 0u);
}

float lawn_slope_layers(glm::vec2 slope, float thicken, float start) {
    // The ground's area over its square's, less that at `start`.
    const float layers = (std::sqrt(1.0f + glm::dot(slope, slope)) - 1.0f / std::cos(start)) * thicken;
    // A layer of so few blades costs a whole draw of the patch and does not show.
    constexpr float kLeast = 0.03f;
    return layers > kLeast ? std::min(layers, static_cast<float>(kMaxLawnLayers)) : 0.0f;
}

float lawn_fill_layers(float off, float zoom, float fill, float per_zoom, float full_zoom) {
    if (!(fill > 0.0f) || !(zoom > 0.0f)) return 0.0f;
    const float radius = per_zoom * zoom;
    return std::min(fill, kMaxLawnFill) * smooth(0.0f, full_zoom, zoom) * (1.0f - smooth(0.5f * radius, radius, off));
}

float lawn_fill_view(float radians, int start) {
    return smooth(glm::radians(static_cast<float>(fill_start_angle(start))), glm::radians(85.0f), radians);
}

float lawn_layer_cover(float cover) { return 1.0f - 0.25f * (1.0f - std::clamp(cover, 0.0f, 1.0f)); }

float flora_edge_fade(float d, float reach, const GrassFade& fade) {
    const float over = reach * fade.length;
    if (!(over > 0.0f)) return 1.0f;
    return 1.0f - fade.amount * (1.0f - std::clamp((reach - d) / over, 0.0f, 1.0f));
}

float lawn_layer_fade(float d, float start, float band) {
    if (!(band > 0.0f)) return d <= start ? 1.0f : 0.0f;
    return 1.0f - smooth(start, start + band, d);
}

Box lawn_patch_bounds(const assets::FloraInstance& patch, float side, float width, float length) {
    // lawn.vert spreads roots over the square on the ground's plane. A blade grows to 110% of its
    // height and bends by at most that far. Allow its full width at the widest random scale and a
    // little slack for rounding at the edge of the view. Neither distance fade can enlarge a blade.
    // Bent over it is up to 1.08 times as long as it is high, and on a slope it may lie any way (lawn_slope_angle).
    const float height = 1.1f * 1.08f * patch.height * length;
    const float wide = 1.2f * width * (side / assets::kLawnCell);
    const float xy = 0.5f * side + height + wide + 0.1f;
    const float z = 0.5f * side * (std::abs(patch.slope.x) + std::abs(patch.slope.y)) + height + wide + 0.1f;
    const glm::vec3 extent(xy, xy, z);
    return {patch.position - extent, patch.position + extent};
}

std::uint32_t lawn_stride(float d, float wide_at) {
    if (!(d > patches_gone(1, wide_at))) return 1;
    if (d > kLawnFarEnd) return 8;
    return d > patches_gone(2, wide_at) ? 4 : 2;
}

std::uint32_t lawn_patch_stride(glm::vec2 p) {
    const auto cx = static_cast<std::int64_t>(std::floor(p.x / assets::kLawnCell));
    const auto cy = static_cast<std::int64_t>(std::floor(p.y / assets::kLawnCell));
    if ((cx & 7) == 0 && (cy & 7) == 0) return 8;
    if ((cx & 3) == 0 && (cy & 3) == 0) return 4; // two's complement: & 3 is the remainder of 4 for negatives too
    if ((cx & 1) == 0 && (cy & 1) == 0) return 2;
    return 1;
}

} // namespace hailstone::render
