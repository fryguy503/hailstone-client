#version 450

// Frame generation, step 3: the in-between frame at the view's size, from the last real frame and this one (the
// pictures without the UI, display-encoded) and step 2's motion at that time. Each pixel takes both frames along the
// motion and blends them by the time. Where the frames disagree there, one of them shows something the other hides:
// a pixel step 2 filled is being covered (only the last frame shows it); one whose last-frame sample lands where
// something nearer was then (fg_scatter.comp's keys at the last frame's places) came out from behind it and takes this
// frame, however alike the colours (a dark character the world turns behind, at night); anything else that disagrees
// was uncovered too and takes this frame. Where a sample leads off the
// screen the other frame is used. Draws without motion of their own (particles, spells, rain: the reactive mask) take
// this frame along the motion, sharp, rather than two copies a little apart. The choices follow kettle-framegen's
// (the same author's Vulkan layer), with the engine's motion and depth in place of its motion search.

layout(set = 0, binding = 8) uniform sampler2D motion_t;     // fg_fill.comp's (scene size; nearest)
layout(set = 0, binding = 5) uniform sampler2D prev_img;     // the last real frame without the UI (view size)
layout(set = 0, binding = 6) uniform sampler2D cur_img;      // this frame without the UI
layout(set = 0, binding = 7) uniform sampler2D reactive_map; // the scene's reactive mask (scene size)
layout(set = 0, binding = 0) uniform sampler2D depth_map;               // this frame's depth (scene size; nearest)
layout(set = 0, binding = 1) uniform sampler2D motion_raw; // its motion; blue a see-through part's depth (0 none)
layout(set = 0, binding = 9, r32ui) uniform readonly uimage2D prev_key_img; // and at each place a frame ago

layout(push_constant) uniform Push {
    vec2 view;  // the view's size, pixels
    float t;    // the in-between time
    float reactive; // 1: reactive_map is the scene's reactive mask; 0: there is none (it holds something else)
} pc;

layout(location = 0) out vec4 o_color;

bool inside(vec2 uv) { return all(greaterThanEqual(uv, vec2(0.0))) && all(lessThanEqual(uv, vec2(1.0))); }

// motion_t's flags (fg_fill.comp): cracks are in (kCrackLow, kCrackHigh), holes above kCrackHigh (1: with a mark,
// 2: without one, 3: without one and without analytic motion).
const float kCrackLow = 0.1;
const float kCrackHigh = 0.5;
const float kHoleNoMark = 2.0;
const int kHiddenSearchMin = 64;
const int kHiddenSearchMax = 512;

float max3(vec3 d) { return max(d.r, max(d.g, d.b)); }

// fg_scatter.comp's keys are a reverse-Z depth's bits + 1 (0: nothing there).
float key_depth(uint k) { return uintBitsToFloat(k - 1u); }

// The nearest key a frame ago round `up` (the 3 x 3 texels): the pictures are at the view's size and the keys at the
// scene's, so a picture's pixel at an edge holds some of what the texels beside it mark (a character's outline).
uint prev_key_round(vec2 up, ivec2 size) {
    ivec2 q = ivec2(up * vec2(size));
    uint k = 0u;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) k = max(k, imageLoad(prev_key_img, clamp(q + ivec2(x, y), ivec2(0), size - 1)).r);
    return k;
}

// This frame's nearest depth at a texel: what it drew there, or a see-through part with motion of its own in front.
float depth_now(ivec2 q, ivec2 size) {
    q = clamp(q, ivec2(0), size - 1);
    return max(texelFetch(depth_map, q, 0).r, texelFetch(motion_raw, q, 0).z);
}

// This frame's sample at `uc` holds some of something nearer than the point (at `depth`): an edge's pixels at the
// view's size are partly what the scene's texel beside them shows (a character's outline, carried along the
// background's motion, would trace the character beside it).
bool edge_now(float depth, vec2 uc, ivec2 size) {
    float d = depth * 1.05 + 1e-6;
    ivec2 q = ivec2(uc * vec2(size));
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            if (depth_now(q + ivec2(x, y), size) > d) return true;
    return false;
}

// This frame's sample at `uc` shows what is at `depth` or beyond: nothing nearer covers it, opaque or see-through.
// The 3 x 3 check matches edge_now: upscaled outline texels beside `uc` are not background either.
bool clear_now(vec2 uc, float depth, ivec2 size) {
    float d = depth * 1.05 + 1e-6;
    ivec2 q = ivec2(uc * vec2(size));
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            if (depth_now(q + ivec2(x, y), size) > d) return false;
    return true;
}

// The last frame's sample at `up` is of something nearer than `depth` (reverse Z; depth 0 is valid far/sky: only a
// missing key means nothing was there).
bool hidden_from(vec2 up, float depth, ivec2 size) {
    uint k0 = prev_key_round(up, size);
    return k0 != 0u && key_depth(k0) > depth * 1.05 + 1e-6;
}

// The last frame's sample along the motion is of something else when, where the point (at `depth`) was then,
// something nearer was (a still character the world turns behind): however alike their colours, they must not be
// blended.
bool hidden_then(float depth, vec2 up, ivec2 size) {
    uint k0 = prev_key_round(up, size);
    return k0 != 0u && key_depth(k0) > depth * 1.05 + 1e-6;
}

void main() {
    vec2 uv = gl_FragCoord.xy / pc.view;
    vec4 f = textureLod(motion_t, uv, 0.0);
    ivec2 size = textureSize(motion_t, 0);
    // At time t the point is (1 - t) of the way from this frame back to the last.
    vec2 uc = uv - (1.0 - pc.t) * f.xy;
    // A crack (fg_fill.comp) shows the surface round it unless this frame has something nearer along its motion: then
    // it is being covered after all (the background behind a thin figure).
    if (f.z > kCrackLow && f.z < kCrackHigh)
        f.z = depth_now(ivec2(uc * vec2(size)), size) > f.w * 1.05 + 1e-6 ? 1.0 : 0.0;
    vec2 up = uv + pc.t * f.xy;
    vec3 c = textureLod(cur_img, uc, 0.0).rgb;
    vec3 p = textureLod(prev_img, up, 0.0).rgb;
    bool in_c = inside(uc), in_p = inside(up);
    // The motion is at the scene's size and this pixel at the view's: at an edge (a character still on the screen
    // against a turning world) the nearest motion texel can be the other side's, which flings the pixel away. Of the
    // 3 x 3 texels round it, take the motion along which the two frames agree best (the centre, a little favoured,
    // when they agree as well). What is nearer is favoured and what is farther held back (kettle-framegen's rule): the
    // background's motion also agrees through a figure thinner than it moves (a sword), with background on both
    // sides, and taking it would cut the figure out. A hole (being covered) keeps its own: this frame shows what
    // covers it there.
    if (f.z < kCrackHigh && in_c && in_p) {
        vec2 texel = 1.0 / vec2(textureSize(motion_t, 0));
        float best = max3(abs(c - p));
        float d_centre = f.w;
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x) {
                if (x == 0 && y == 0) continue;
                vec4 g = textureLod(motion_t, uv + vec2(x, y) * texel, 0.0);
                vec2 gc = uv - (1.0 - pc.t) * g.xy, gp = uv + pc.t * g.xy;
                // Resolve a neighbour's crack the same way as the centre's before deciding to skip it: a crack that
                // is being covered now is a hole and must not supply the background's motion.
                if (g.z > kCrackLow && g.z < kCrackHigh)
                    g.z = depth_now(ivec2(gc * vec2(size)), size) > g.w * 1.05 + 1e-6 ? 1.0 : 0.0;
                if (g.z > kCrackHigh || !inside(gc) || !inside(gp)) continue;
                vec3 cc = textureLod(cur_img, gc, 0.0).rgb, pp = textureLod(prev_img, gp, 0.0).rgb;
                float cost = max3(abs(cc - pp)) + 0.02;
                if (g.w > d_centre * 1.05 + 1e-6) cost -= 0.04;              // nearer: a figure's edge
                else if (g.w * 1.05 + 1e-6 < d_centre) cost += 0.15;          // farther
                if (cost < best) {
                    best = cost;
                    f = g;
                    uc = gc;
                    up = gp;
                    c = cc;
                    p = pp;
                }
            }
    }
    vec3 result;
    if (!in_p) {
        result = c;
    } else if (!in_c) {
        result = p;
    } else if (f.z > kCrackHigh) {
        // Being covered: only the last frame shows it. Where the last frame had something nearer at that place (the
        // background between a character's legs, which the other leg covered then), this frame may show it still,
        // along the motion. Where neither frame shows it, the nearest sample of either that shows background stands
        // in (each frame looked at round its own place, out to beyond a limb's width). What is seen through a glass
        // shield counts as covered: its colour is the shield's too, and taking it would lay a second shield beside
        // the first.
        result = p;
        if (f.z > kHoleNoMark) {
            // No analytic motion to trust for this hole: skip the hidden/search and use the neutral fallback.
            result = textureLod(prev_img, uv, 0.0).rgb;
        } else if (hidden_from(up, f.w, size)) {
            if (clear_now(uc, f.w, size)) {
                result = c;
            } else {
                vec2 texel = 1.0 / vec2(size);
                const vec2 kDirs[8] = vec2[](vec2(1.0, 0.0), vec2(-1.0, 0.0), vec2(0.0, 1.0), vec2(0.0, -1.0),
                                             vec2(0.7071, 0.7071), vec2(-0.7071, 0.7071), vec2(0.7071, -0.7071),
                                             vec2(-0.7071, -0.7071));
                // A hole with longer motion can hide more of the last frame: widen the search with the full motion
                // length, up to the bounded maximum.
                float motion = max(abs(f.x) * size.x, abs(f.y) * size.y);
                int rmax = kHiddenSearchMin;
                while (float(rmax) < motion && rmax < kHiddenSearchMax) rmax *= 2;
                bool found = false;
                for (int r = 1; r <= rmax && !found; r *= 2)
                    for (int d = 0; d < 8 && !found; ++d) {
                        vec2 o = kDirs[d] * float(r) * texel;
                        if (inside(up + o) && !hidden_from(up + o, f.w, size)) {
                            result = textureLod(prev_img, up + o, 0.0).rgb;
                            found = true;
                        } else if (inside(uc + o) && clear_now(uc + o, f.w, size)) {
                            result = textureLod(cur_img, uc + o, 0.0).rgb;
                            found = true;
                        }
                    }
                // Neither sample is known clear: use the last picture at the output position, a defined neutral
                // choice rather than either known-hidden p@up or the covering c@uc.
                if (!found) result = textureLod(prev_img, uv, 0.0).rgb;
            }
        }
    } else if (hidden_then(f.w, up, size)) {
        result = c; // the last frame had something nearer there (the point came out from behind it): this frame's
    } else if (edge_now(f.w, uc, size)) {
        result = p; // this frame's sample is at a nearer thing's edge, the last frame's is clear: the last frame's
    } else {
        vec3 d = abs(c - p);
        float disagree = smoothstep(0.08, 0.25, max(d.r, max(d.g, d.b)));
        result = mix(mix(p, c, pc.t), c, disagree);
    }
    float reactive = pc.reactive > 0.5 ? textureLod(reactive_map, uc, 0.0).r : 0.0;
    // Not in a hole: there this frame's sample is what covers the place (a character), and taking some of it would
    // lay a see-through copy of the character over water, rain or a spell beside it.
    if (in_c && f.z < kCrackHigh) result = mix(result, c, clamp(reactive / 0.9, 0.0, 1.0));
    o_color = vec4(result, 1.0);
}
