#version 450
#extension GL_GOOGLE_include_directive : require

// The calm distance beside SMAA (shaders/far_steady.glsl, render/vk_context.cpp): the short history of the zone's far
// ground and buildings, which are drawn jittered and marked in the scene's alpha. rgb: the pixel's colour with its
// ambient occlusion, averaged over about kFarFrames frames; a: its view depth, positive where the pixel and all eight
// round it are marked, negative for every other pixel of ours. A pixel that is not ours keeps its own colour, with a 0.

layout(set = 0, binding = 0) uniform sampler2D scene;
layout(set = 0, binding = 1) uniform usampler2D ao_map;   // shaders/ao.frag: the term and its depth (ao_pack.glsl)
layout(set = 0, binding = 2) uniform sampler2D depth_map; // the scene's depth (sample 0)
layout(set = 0, binding = 3) uniform sampler2D history;   // the last frame's result, linear
layout(set = 0, binding = 4) uniform sampler2D history_texel; // the same image, nearest
layout(set = 0, binding = 5) uniform sampler2D fog_half;      // shaders/zone_fog.frag: the fog past the zone's edge

layout(push_constant) uniform Push {
    mat4 reproject; // this frame's clip space (unjittered) to the last frame's (render/temporal.h)
    vec4 depth;     // view depth = y / (d + x); z: the AO: 0 off, 1 full size, 2 half; w: the cosine at the corners
    vec4 params; // x: 1 to take this frame alone; y: exposure; z: where the edge's fog begins, negative: not drawn
} pc;

layout(location = 0) out vec4 o_color;

// The frames the history averages over: a far edge's step settles to the mean of its jittered places.
const float kFarFrames = 16.0;
// The history is clipped to the 3 x 3 neighbourhood's mean, this many deviations either side.
const float kClipSigmas = 2.0;
// And wider by this many times the neighbourhood's mean brightness: a thin edge that a frame misses keeps its
// history, and a bright effect's leftover is still cut at about three times the wall's brightness.
const float kClipRoom = 2.0;
// The history holds this point where its view depth is within this share of the expected one, or this many units.
const float kDepthShare = 0.02;
const float kDepthUnits = 1.0;
// The eight neighbours in a mask of the 3 x 3, a bit each, row by row.
const uint kAllNeighbours = 0x1EFu;

#include "ao_blur.glsl"
#include "far_steady.glsl"

float view_depth(float d) { return ao_view_depth(d, pc.depth.xy); }

float luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
// Bright samples squeezed before they are mixed (by the exposed luma), as taa_resolve.frag does; expand undoes it.
vec3 compress(vec3 c) { return c / (1.0 + luma(c) * pc.params.y); }
vec3 expand(vec3 c) { return c / max(1.0 - luma(c) * pc.params.y, 1e-4); }

vec3 to_ycocg(vec3 c) {
    return vec3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}
vec3 from_ycocg(vec3 c) { return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }

// The history at `uv` through a Catmull-Rom spline (the five bilinear taps of taa_resolve.frag), each channel kept
// between the smallest and the largest of the taps: the spline's negative weights would else undershoot beside a bright
// edge, frame after frame into a dark rim, so resampling adds no value that was not there.
vec3 history_at(vec2 uv) {
    vec2 size = vec2(textureSize(scene, 0));
    vec2 pos = uv * size;
    vec2 c = floor(pos - 0.5) + 0.5;
    vec2 f = pos - c;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 t0 = (c - 1.0) / size;
    vec2 t3 = (c + 2.0) / size;
    vec2 t12 = (c + w2 / w12) / size;
    float a = w12.x * w0.y, b = w0.x * w12.y, m = w12.x * w12.y, d = w3.x * w12.y, e = w12.x * w3.y;
    vec3 s0 = textureLod(history, vec2(t12.x, t0.y), 0.0).rgb;
    vec3 s1 = textureLod(history, vec2(t0.x, t12.y), 0.0).rgb;
    vec3 s2 = textureLod(history, t12, 0.0).rgb;
    vec3 s3 = textureLod(history, vec2(t3.x, t12.y), 0.0).rgb;
    vec3 s4 = textureLod(history, vec2(t12.x, t3.y), 0.0).rgb;
    vec3 value = (s0 * a + s1 * b + s2 * m + s3 * d + s4 * e) / (a + b + m + d + e);
    return clamp(value, min(min(min(s0, s1), min(s2, s3)), s4), max(max(max(s0, s1), max(s2, s3)), s4));
}

// The 3 x 3 round p is covered by four gathers, the k-th's 2 x 2 texels sharing the corner gather_corner gives
// (ao_blur.glsl); clamp-to-edge repeats the border's texels, which are neighbours anyway. Its c-th texel, in
// textureGather's order, has the bit gather_bit(k, c) of a mask of the 3 x 3.
vec2 gather_corner(ivec2 p, int k) { return vec2(p + ivec2(k & 1, k >> 1)) / vec2(textureSize(scene, 0)); }
uint gather_bit(int k, int c) {
    const int offsets[4] = int[](3, 4, 1, 0);
    return 1u << uint((k & 1) + 3 * (k >> 1) + offsets[c]);
}

// The marked neighbours of the unmarked pixel p; `under_blend`: a neighbour lies under a blend (far_blended).
uint marked_neighbours(ivec2 p, out bool under_blend) {
    uint marks = 0u;
    uint under = 0u;
    for (int k = 0; k < 4; ++k) {
        vec4 alpha = textureGather(scene, gather_corner(p, k), 3);
        for (int c = 0; c < 4; ++c) {
            if (far_marked(alpha[c])) marks |= gather_bit(k, c);
            if (far_blended(alpha[c])) under |= gather_bit(k, c);
        }
    }
    under_blend = (under & kAllNeighbours) != 0u;
    return marks;
}

// The neighbours clearly in front of p, whose depth is `d`; `front` takes the nearest of the ones in `marks`.
uint neighbour_depths(ivec2 p, float d, uint marks, inout float front) {
    uint nearer = 0u;
    for (int k = 0; k < 4; ++k) {
        vec4 depths = textureGather(depth_map, gather_corner(p, k));
        for (int c = 0; c < 4; ++c) {
            uint bit = gather_bit(k, c);
            if (depths[c] > d * kGapDepth) nearer |= bit;
            if ((marks & bit) != 0u) front = max(front, depths[c]);
        }
    }
    return nearer;
}

// The history of the place `uv`, whose view depth was then `expected`; false: none. A texel is used only if it is ours
// and holds that depth. Where the four round the place all do and are inside the marks (a above 0), every texel of the
// spline's 4 x 4 is ours; else the spline's outer taps and negative weights could bring in a colour that is not.
bool read_history(vec2 uv, float expected, out vec3 colour) {
    vec2 size = vec2(textureSize(scene, 0));
    vec2 pos = uv * size - 0.5;
    ivec2 base = ivec2(floor(pos));
    // The four texels round the place, their depths in one gather.
    vec4 then = textureGather(history_texel, (vec2(base) + 1.0) / size, 3);
    bvec4 held = notEqual(then, vec4(0.0));
    bvec4 close = lessThanEqual(abs(abs(then) - expected), vec4(max(kDepthShare * expected, kDepthUnits)));
    bvec4 valid = bvec4(held.x && close.x, held.y && close.y, held.z && close.z, held.w && close.w);
    colour = vec3(0.0);
    if (!any(valid)) return false;
    if (all(valid) && all(greaterThan(then, vec4(0.0)))) {
        colour = history_at(uv);
        return true;
    }
    // The bilinear mean of the valid ones, in textureGather's order.
    vec2 f = pos - vec2(base);
    vec4 weights = vec4((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y)) * vec4(valid);
    float whole = dot(weights, vec4(1.0));
    if (whole <= 0.0) return false;
    const ivec2 offsets[4] = ivec2[](ivec2(0, 1), ivec2(1, 1), ivec2(1, 0), ivec2(0, 0));
    ivec2 hi = textureSize(scene, 0) - 1;
    for (int i = 0; i < 4; ++i)
        if (weights[i] > 0.0)
            colour += texelFetch(history_texel, clamp(base + offsets[i], ivec2(0), hi), 0).rgb * weights[i];
    colour /= whole;
    return true;
}

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 hi = textureSize(scene, 0) - 1;
    vec4 own = texelFetch(scene, p, 0);
    float own_d = texelFetch(depth_map, p, 0).r;
    bool marked = far_marked(own.a);
    // Ours: a far marked pixel, or one beside it (far_beside) in front of which a marked neighbour lies (sky counts as
    // behind). Neither with a neighbour under a blend (far_blended). A marked pixel lies past kFarStart from the eye, so
    // an unmarked one nearer than that anywhere on the screen has none in front.
    // The 1: as if the nearest depth there can be lay in front, so only what no neighbour can make ours ends here.
    if (!marked && (!far_beside(own.a, own_d, 1.0) || view_depth(own_d) < kFarStart * pc.depth.w)) {
        o_color = vec4(own.rgb, 0.0);
        return;
    }
    uint marks = 0u;    // the marked neighbours, as kAllNeighbours numbers them
    uint nearer = 0u;   // the neighbours clearly in front (kGapDepth)
    float front = -1.0; // the depth of the nearest marked neighbour
    if (!marked) {
        bool under_blend;
        marks = marked_neighbours(p, under_blend);
        if (marks != 0u) nearer = neighbour_depths(p, own_d, marks, front);
        if (under_blend || front <= own_d || !far_beside(own.a, own_d, front)) {
            // The colour stays; with a 0 read_history never takes it.
            o_color = vec4(own.rgb, 0.0);
            return;
        }
    }
    // The ambient occlusion, as post.frag applies it to the pixel's own depth.
    float ao = 1.0;
    if (own_d > 0.0 && pc.depth.z > 0.5) {
        float term = pc.depth.z > 1.5 ? blurred_ao_half(ao_map, p, view_depth(own_d), pc.depth.xy)
                                      : blurred_ao(ao_map, p, pc.depth.xy);
        float share = far_ao_share(own.a) * far_fog_through(fog_half, p, view_depth(own_d), pc.params.z);
        ao = mix(1.0, term, share);
    }

    // The 3 x 3 neighbourhood's mean and deviations in the squeezed YCoCg space, with this pixel's AO.
    vec3 m1 = vec3(0.0), m2 = vec3(0.0);
    bool under_blend = false; // a marked pixel's: a neighbour lies under a blend
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            vec3 rgb = own.rgb;
            if (x != 0 || y != 0) {
                ivec2 q = clamp(p + ivec2(x, y), ivec2(0), hi);
                vec4 near = texelFetch(scene, q, 0);
                rgb = near.rgb;
                if (marked && far_marked(near.a)) marks |= 1u << uint((y + 1) * 3 + x + 1);
                if (marked && far_blended(near.a)) under_blend = true;
            }
            vec3 c = to_ycocg(compress(rgb * ao));
            m1 += c;
            m2 += c * c;
        }
    if (under_blend) {
        o_color = vec4(own.rgb, 0.0);
        return;
    }
    // A marked pixel's marked neighbours may lie nearer.
    if (marked && marks != 0u) nearer = neighbour_depths(p, own_d, marks, front);
    // A marked pixel takes the nearest of itself and its marked neighbours: the jitter swaps which wall a far edge
    // shows.
    float d = marked ? max(own_d, front) : front;
    // Gaps open at T-junctions between triangles that take the jitter and ones that do not: the two move apart by up to
    // half a pixel and what lies behind shows through. Such a pixel, between a marked neighbour in front of it and an
    // unmarked one opposite, takes the marked one's colour.
    vec3 colour = own.rgb;
    uint gap = far_gap(nearer, marks);
    if (gap != 0u) {
        int i = findLSB(gap);
        colour = texelFetch(scene, clamp(p + ivec2(i % 3, i / 3) - 1, ivec2(0), hi), 0).rgb;
    }
    vec3 now = colour * ao;
    float z = view_depth(d);
    vec3 mean = m1 / 9.0;
    vec3 sigma = sqrt(max(m2 / 9.0 - mean * mean, vec3(0.0)));
    vec3 room = vec3(kClipRoom * mean.x);
    vec3 box_lo = mean - kClipSigmas * sigma - room;
    vec3 box_hi = mean + kClipSigmas * sigma + room;

    vec3 blended = now;
    if (pc.params.x < 0.5) {
        vec2 size = vec2(textureSize(scene, 0));
        vec2 uv = (vec2(p) + 0.5) / size;
        vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
        vec4 prev = pc.reproject * vec4(ndc, d, 1.0);
        if (prev.w > 1e-6) {
            vec2 prev_uv = prev.xy / prev.w * vec2(0.5, -0.5) + 0.5;
            if (all(greaterThanEqual(prev_uv, vec2(0.0))) && all(lessThanEqual(prev_uv, vec2(1.0)))) {
                // The depth this point had then: reproject takes w = 1, so prev.w is last depth over this one.
                float expected = prev.w * z;
                vec3 then;
                if (read_history(prev_uv, expected, then)) {
                    vec3 h = to_ycocg(compress(then));
                    vec3 hist = expand(from_ycocg(clamp(h, box_lo, box_hi)));
                    blended = mix(hist, now, 1.0 / kFarFrames);
                }
            }
        }
    }
    // Negative unless the pixel lies inside the marks: read_history.
    o_color = vec4(blended, marked && marks == kAllNeighbours ? z : -z);
}
