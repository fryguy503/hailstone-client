#version 450
#extension GL_GOOGLE_include_directive : require

// Hailstone's lawn (render/flora_renderer.h, assets/zone_flora.h): a patch per instance, its blades built here, no
// texture. A patch's blades come in a fixed order, placed by a low-discrepancy sequence (R2) shifted per patch, so
// any first few of them cover the square evenly: the draw (the push block's lod) takes the first lod.x, and with
// distance the last of them shrink away one by one while the rest widen (lawn_blades), so no draw's switch shows.
// Each nearby tuft has a curved central blade and two shorter shoots. They follow the patch's slope, sway
// with the wind and bend away from whoever walks through them. Their height varies around the patch's own
// (assets::lawn_height_noise). Modern lighting uses the same vertex light as flora.vert and the sun in lawn.frag.

#include "lighting.glsl"
#include "lawn_shape.glsl"

layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 time; // x seconds, y the last frame's (the motion's)
    vec4 lod;    // x this draw's blades, y segments, z kLawnCell, w kLawnBladeWidth
    vec4 curve;  // x kLawnFull, y kLawnNear, z kLawnMid
    vec4 counts; // xyz kLawnLods' blades at Grass Density (render::lawn_lod_blades)
} pc;

// render/scene_lighting.h SceneLighting.
layout(std430, set = 0, binding = 0) readonly buffer Lighting {
    SCENE_LIGHTING_FIELDS
} lighting;

// render/flora_renderer.cpp FloraFrame.
layout(std430, set = 0, binding = 1) readonly buffer Frame {
    vec4 classic;    // rgb the classic lighting's one light (linear), w 1 modern
    vec4 params;     // x the pushers
    vec4 pushers[8]; // xyz a foot, w how far round it the plants bend
} frame;

#ifndef HAILSTONE_NO_LAMP_SHADOWS // optional: a backend without light shadow cubes
layout(set = 1, binding = 4) uniform sampler2DArrayShadow point_map; // the lights' cubes (render/point_shadows.h)
vec3 point_shadow_data(int entry) {
    return vec3(lighting.point_shadow_slot[entry].xy, lighting.point_shadow_light[entry].w);
}
#endif

layout(location = 0) in vec4 i_position_turn; // xyz the patch's centre on the ground
layout(location = 1) in vec4 i_size;          // x the square's side, y the blades' height, zw the slope (dz/dx, dz/dy)
layout(location = 2) in uint i_color;         // the ground's colour (RGBA8)
layout(location = 3) in uint i_flags;         // bits 0..7 the share of the blades that stand (of 255; an edge's fray)

layout(location = 0) out vec3 v_light; // modern: the shadowless light; classic: the light
layout(location = 1) out vec3 v_world;
layout(location = 2) out vec3 v_normal; // the blade's face before turning towards the camera
layout(location = 3) flat out vec3 v_ground; // the ground's colour (display values)
layout(location = 4) out float v_up;    // 0 at the root, 1 at the tip
layout(location = 5) flat out float v_shade; // the blade's own shade, about 1
layout(location = 8) out vec3 v_blade; // signed side, unsigned side, distance blend
#ifdef HAILSTONE_SCENE_MOTION
layout(location = 6) out vec4 v_now;    // the motion (shaders/motion.glsl): this frame's place, unjittered
layout(location = 7) out vec4 v_then;   // and the last frame's

#define MOTION_SET 1
#include "motion.glsl"
#endif

uint hash(uint x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float next(inout uint s) {
    s = hash(s + 0x9e3779b9u);
    return float(s & 0xffffu) / 65535.0;
}

// render/flora_renderer.cpp lawn_blades, line for line: how many of a patch's blades stand at distance `d`.
float lawn_blades(float d) {
    if (!(d > pc.curve.x)) return pc.counts.x;
    if (d <= pc.curve.y) return mix(pc.counts.x, pc.counts.y, smoothstep(pc.curve.x, pc.curve.y, d));
    if (d <= pc.curve.z) return mix(pc.counts.y, pc.counts.z, smoothstep(pc.curve.y, pc.curve.z, d));
    return pc.counts.z;
}

// Where a point of a blade is at `sec` seconds (the wind moves it): also its bend, rise and the way across it, for
// its face. Run again at the last frame's time for its motion (shaders/motion.glsl).
vec3 blade_at(float sec, vec3 root, float height, float lean_turn, float lean, float phase, float facing, float t,
              float edge, float width, float far_shape, out vec2 bend, out float rise, out vec3 across) {
    // Where the tip goes: its own lean, the wind (a steady push, gusts rolling across the zone in the wind's direction
    // and a flutter of its own), and away from a pusher's feet.
    bend = vec2(cos(lean_turn), sin(lean_turn)) * lean;
    vec4 wind = lighting.wind;
    float roll = dot(root.xy, wind.xy) * 0.02;
    float gust = 0.5 + 0.5 * sin(sec * 1.1 - roll) * sin(sec * 0.43 - roll * 0.7 + 1.3);
    float flutter = sin(sec * 2.7 + phase) * 0.5 + sin(sec * 4.1 + phase * 1.7) * 0.25;
    float strength = wind.z * (0.35 + wind.w * gust);
    bend += wind.xy * (strength * height * 0.6) + vec2(cos(phase), sin(phase)) * (flutter * height * (0.04 + 0.08 * wind.z));
    int n = int(frame.params.x + 0.5);
    float press = 0.0;
    for (int k = 0; k < n; ++k) {
        vec4 q = frame.pushers[k];
        vec2 d = root.xy - q.xy;
        float dist = length(d);
        if (dist >= q.w || abs(root.z - q.z) > 10.0) continue;
        float b = 1.0 - dist / q.w;
        b = b * b * (3.0 - 2.0 * b);
        vec2 away = dist > 1e-3 ? d / dist : vec2(cos(facing), sin(facing));
        bend += away * (b * height * 0.8);
        press = max(press, b);
    }
    if (lighting.detail.w > 0.0 && distance(root, lighting.camera.xyz) < 70.0) {
        for (int i = 0; i < int(lighting.detail.w); ++i) {
            vec4 m = lighting.marks[i];
            float weight = (1.0 - smoothstep(0.0, 1.8, m.w)) * (1.0 - smoothstep(0.3, 2.1, distance(root, m.xyz)));
            bend += lighting.mark_axes[i].xy * (height * weight * 0.45);
            press = max(press, weight);
        }
    }
    float reach = length(bend);
    float limit = height * 0.9;
    if (reach > limit) {
        bend *= limit / reach;
        reach = limit;
    }
    // Hidden blades have zero height: keep them collapsed at the root rather than sending 0/0 to gl_Position.
    float bend_fraction = 0.0;
    if (height > 0.0) bend_fraction = reach / height;
    rise = height * (1.0 - 0.5 * bend_fraction * bend_fraction) * (1.0 - 0.25 * press);
    across = vec3(cos(facing), sin(facing), 0.0);
    // Nearby blades bow out from the root and taper to a point.
    float profile = lawn_profile(t, far_shape);
    return root + vec3(bend * lawn_curve(t, far_shape), rise * t) + across * (edge * width * 0.5 * profile);

}

#include "scene_clip.glsl"

void main() {
    int pieces = max(int(pc.lod.y + 0.5), 1);
    int per_blade = (pieces - 1) * 6 + 3;
    int blade = int(uint(gl_VertexIndex) / uint(per_blade)); // unsigned: no signed divide (FXC X3556)
    int vertex = gl_VertexIndex - blade * per_blade;

    // The blade's own draws, from where the patch stands (the same blade every frame, in every draw) and its number.
    vec3 centre = i_position_turn.xyz;
    uvec2 cell = uvec2(ivec2(floor(centre.xy * 4.0)));
    uint patch_seed = hash(cell.x * 73856093u ^ cell.y * 19349663u);
    uint s = hash(patch_seed ^ uint(blade) * 83492791u);
    bool near_tuft = pieces == 3;
    int shoot = lawn_shoot(vertex);
    float t = lawn_level(vertex, near_tuft);
    float edge = lawn_side(vertex, near_tuft);

    vec2 shift = vec2(float(patch_seed & 0xffffu), float(patch_seed >> 16)) / 65535.0;
    vec2 at = (fract(shift + float(blade) * vec2(0.7548776662, 0.5698402910)) - 0.5) * i_size.x;
    bool meadow = lighting.params.x > 0.5 && lighting.detail.y > 0.5;
    // Keep the roots on the sampled slope, within the patch. Use a
    // separate seed so motion and LOD transitions keep the same blade.
    uint jitter = hash(s ^ 0xac9be31du);
    vec2 offset = vec2(jitter & 65535u, jitter >> 16) / 65535.0 - 0.5;
    at += offset * min(vec2(0.18 * i_size.x), i_size.x - 2.0 * abs(at));
    // Keep each offshoot on the same ground plane, just off centre.
    if (shoot != 0) {
        uint scatter = hash(s ^ (shoot < 0 ? 0xafa1u : 0x2facu));
        vec2 spread = vec2(scatter & 65535u, scatter >> 16) / 65535.0 - 0.5;
        at += spread * min(vec2(0.24), i_size.x - 2.0 * abs(at));
    }
    vec3 root = centre + vec3(at, dot(at, i_size.zw));
    // Match the CPU's patch distance. Using individual roots here can
    // leave a blade standing when the next draw drops it.
    float d = distance(centre, lighting.camera.xyz);
    float shown = lawn_blades(d);
    float grown = lawn_growth(shown, float(blade));
    float far_shape = smoothstep(pc.curve.y, pc.curve.z, d);
    // At the lawn's edge only a share of them, by a draw of their own (the same blades in every draw).
    if (float(hash(s ^ 0x5bd1e995u) & 0xffffu) / 65535.0 >= float(i_flags & 0xffu) / 255.0) grown = 0.0;
    float height = i_size.y * (0.85 + 0.25 * next(s)) * grown;
    // Combed: the blades lean the way a slowly turning field over the zone points (broad swathes of grass lying
    // together), each a little off it. Each turns its flat side a way of its own, so the blades' wide faces do not all
    // line up across a swathe (seen from one way all broad, from another all edge-on).
    vec2 g = root.xy * 0.011;
    float comb = sin(g.x + sin(g.y * 1.7) * 1.3) * 1.6 + sin(g.y * 0.8 - g.x * 0.6 + 2.0) * 1.2;
    float lean_turn = comb + (next(s) - 0.5) * 0.9;
    float facing = next(s) * 6.2831853;
    float lean = height * (0.4 + 0.25 * next(s));
    // Wider as fewer stand (render::lawn_blade_width), and as the patch covers more squares far off.
    float width = pc.lod.w * sqrt(pc.counts.x / max(shown, 1.0)) * (i_size.x / pc.lod.z) * (0.8 + 0.4 * next(s));
    if (grown <= 0.0) width = 0.0;
    v_shade = 0.94 + 0.12 * next(s);
    if (meadow) {
        vec2 p = root.xy;
        float tuft = sin(dot(p, vec2(0.71, -0.38)) + sin(p.y)) * sin(dot(p, vec2(0.24, 0.59)));
        float blade_size = next(s);
        // Thin the frayed border irregularly, leaving interiors full.
        float edge_cover = float(i_flags & 0xffu) / 255.0;
        float fringe = mix(0.51 + 0.43 * blade_size + 0.22 * tuft, 1.0, edge_cover);
        height *= meadow_height(blade_size, tuft) * min(fringe, 1.0);
        lean *= 0.35 + 0.66 * next(s);
        lean_turn += 1.15 * tuft + 3.5 * (next(s) - 0.5);
        width *= meadow_width(next(s));
        v_shade *= 0.86 + 0.25 * blade_size + 0.10 * tuft;
    } else {
        // Break up parallel rows without losing the prevailing direction.
        lean_turn += (next(s) - 0.5) * 1.8;
        lean *= 0.55 + 0.65 * next(s);

        float stature = 0.72 + 0.28 * next(s);
        height *= stature;
        lean *= stature;
        v_shade *= 0.8 + 0.24 * stature;
    }
    float phase = next(s) * 6.2831853;

    // The shoots share the centre's wind and edge thinning.
    // Fold them away before the far draw has just one triangle left.
    if (shoot != 0) {
        uint seed = hash(s ^ (shoot < 0 ? 0x3137u : 0x91c5u));
        float scale = lawn_shoot_scale(next(seed), far_shape);
        height *= scale;
        lean = height * (0.28 + 0.39 * next(seed));
        lean_turn += float(shoot) * (0.85 + 1.3 * next(seed));
        facing += float(shoot) * (0.65 + 1.5 * next(seed));
        width *= (0.72 + 0.35 * next(seed)) * (1.0 - far_shape);
        v_shade *= 0.83 + 0.21 * next(seed);
    } else {
        width *= mix(0.78, 1.0, far_shape);
    }

    // A gentle twist at the shoulder, gone before the single triangle.
    facing += (phase - 3.14159265) * 0.22 * t * (1.0 - far_shape);
    vec2 bend;
    float rise;
    vec3 across;
    vec3 p = blade_at(pc.time.x, root, height, lean_turn, lean, phase, facing, t, edge, width, far_shape,
                      bend, rise, across);
#ifdef HAILSTONE_SCENE_MOTION
    if (temporal.info.x > 0.0) {
        vec2 then_bend;
        float then_rise;
        vec3 then_across;
        vec3 then_p = blade_at(pc.time.y, root, height, lean_turn, lean, phase, facing, t, edge, width, far_shape,
                               then_bend, then_rise, then_across);
        motion_clips(p, then_p, v_now, v_then);
    } else {
        v_now = v_then = vec4(0.0, 0.0, 0.0, 1.0);
    }
#endif

    // The face: across the blade and along it (the curve's slope there).
    vec3 along = normalize(vec3(bend * mix(2.0 * t, 1.0, far_shape), max(rise, 0.01)));
    vec3 normal = normalize(cross(across, along));

    v_world = p;
    v_normal = normal;
    v_up = t;
    v_blade = vec3(edge, abs(edge), smoothstep(pc.curve.x, pc.curve.z, d));
    v_ground = unpackUnorm4x8(i_color).rgb;
    if (frame.classic.w > 0.5) {
        const vec3 up = vec3(0.0, 0.0, 1.0);
        float sky_share;
        vec3 placed = probe_light(lighting.probe, lighting.sky.w, sky_share);
        vec3 light = hemisphere(up, lighting.sky.rgb, lighting.ground.rgb) * sky_share + placed +
                     to_linear(lighting.special_ambient.rgb) + lighting.vision.rgb;
        int count = int(lighting.params.y + 0.5);
        vec3 carried_sum = vec3(0.0), carried_top = vec3(0.0);
#ifndef HAILSTONE_NO_LAMP_SHADOWS
        // A blade shrunk away takes no lookup.
        float shadow_share = height > 0.0 ? plant_shadow_share(d) : 0.0;
#endif
        for (int i = 0; i < count; ++i) {
            vec3 c = point_light_modern(lighting.lights[i], p, up, 0.5);
#ifndef HAILSTONE_NO_LAMP_SHADOWS
            c = plant_shadowed_light(c, point_map, lighting.point_shadow_params, lighting.lights[i], root, shadow_share);
#endif
            add_scene_light(light, carried_sum, carried_top, lighting.carried, i, c);
        }
        light += carried_light_total(carried_sum, carried_top, lighting.carried);
        v_light = light;
    } else {
        v_light = frame.classic.rgb;
    }
    gl_Position = scene_clip(pc.view_proj, vec4(p, 1.0));
}
