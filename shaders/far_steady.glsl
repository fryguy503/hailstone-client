// The calm distance beside SMAA (render/far_reach.h, docs/graphics.md "SMAA"): what the builds of zone.vert, zone.frag
// and post.frag with HAILSTONE_FAR_STEADY share with far_history.frag. Vulkan only. Also compiled by the CPU tests with
// GLM.
#ifndef HAILSTONE_FAR_STEADY_GLSL
#define HAILSTONE_FAR_STEADY_GLSL

// The history begins at this distance from the eye and is whole at the second (world units): nearer, a stair or a sill
// is several pixels high and SMAA alone does.
const float kFarStart = 120.0f;
const float kFarFull = 160.0f;

// A vertex of the zone's own still ground and buildings holds -(this + its reach) in light_or_sway.w, where -1, -2 and
// -3 mean something else (render/far_reach.h).
const float kFarReachBase = 4.0f;

// The share of the frame's jitter a vertex takes: `w` its light_or_sway.w, `eye_distance` its distance from the eye.
// None before every triangle at the vertex lies past kFarStart as a whole.
float far_jitter_share(float w, float eye_distance) {
    if (w > -kFarReachBase) return 0.0f;
    float nearest = eye_distance + w + kFarReachBase;
    return smoothstep(kFarStart, kFarFull, nearest);
}

// The mark of a pixel the history takes, in the scene's alpha beside the AO's share (ao_share.glsl): the share negative,
// in whole steps of 1/64. A blend over it multiplies it: the share stays right, less the cover, but it falls between the
// steps and is no mark any more. About one pixel in 30 hits a step by chance and would put the blend's colour into the
// history; its neighbours under the same blend give it away (far_blended), and far_history.frag leaves it out.
const float kFarShareSteps = 64.0f;
float far_mark(float share) { return -clamp(floor(share * kFarShareSteps + 0.5f), 1.0f, kFarShareSteps) / kFarShareSteps; }
bool far_marked(float alpha) {
    float steps = -alpha * kFarShareSteps;
    return steps >= 1.0f && steps == floor(steps);
}
// Whether something is blended over a marked pixel here: negative, but no mark any more. A pixel beside such a one shows
// this frame alone.
bool far_blended(float alpha) { return alpha < 0.0f && !far_marked(alpha); }
#ifdef __cplusplus
// GLSL's names below, for the CPU's builds.
using glm::bitfieldReverse;
using uint = glm::uint;
#endif

// The gaps between triangles that take the jitter and ones that do not (far_history.frag), from the 3 x 3 round a
// pixel as bits (y + 1) * 3 + x + 1: `nearer` the neighbours clearly in front of it, `marks` the marked ones. Returns
// the marked and nearer neighbours whose opposite (bit 8 - i) is nearer and unmarked; 0: no gap. The centre bit counts
// for nothing.
uint far_gap(uint nearer, uint marks) {
    uint moved = nearer & marks;
    uint still = nearer & ~marks;
    return moved & (bitfieldReverse(still) >> 23u); // bit i of the nine from bit 8 - i
}
// The AO's share from the scene's alpha, marked or not.
float far_ao_share(float alpha) { return abs(alpha); }

// A neighbour is clearly in front where its depth (reverse Z) is over this many times the pixel's own: less may be the
// slope of one surface. Sky is 0, behind everything.
const float kGapDepth = 1.02f;

// Whether an unmarked pixel may show what lies beside a far edge, given its alpha, its depth and `front`, the depth of
// the nearest marked neighbour in front of it. The sky and an alpha above 0 (never marked) may. Below 0 something is
// blended over a marked pixel (a spark), which the history would smear into a trail. Exactly 0 is something glowing or
// unlit, or a full cover over a marked pixel: only a clearly nearer neighbour tells an edge from a slanted wall.
bool far_beside(float alpha, float depth, float front) {
    if (depth <= 0.0f || alpha > 0.0f) return true;
    return alpha == 0.0f && front > depth * kGapDepth;
}

#ifndef __cplusplus
// What the fog past the zone's edge lets through of the scene at pixel p, whose view depth is `z`: it does not lower
// the alpha's share with the calm distance on, as that would take the marks. `clear`: the view depth up to which
// nothing is fogged, negative: no fog this frame. `fog`: zone_fog.frag's picture, whose texel q stands at pixel 2q.
float far_fog_through(sampler2D fog, ivec2 p, float z, float clear) {
    if (clear < 0.0f || z <= clear) return 1.0f;
    return textureLod(fog, (vec2(p) * 0.5f + 0.5f) / vec2(textureSize(fog, 0)), 0.0f).a;
}
#endif

#endif
