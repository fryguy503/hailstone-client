#version 450
#extension GL_GOOGLE_include_directive : require

#include "ao_kernel.glsl"
#include "ao_depth_mips.glsl"
#include "ao_pack.glsl"
#include "ao_half.glsl"

// Screen-space ambient occlusion (render/vk_context.h AoView): view positions rebuilt from depth, the normal from
// the nearer neighbour on each axis, and bounded angular occlusion over a spiral of samples within `radius`.
// The spiral follows McGuire et al.'s scalable AO; a 4 x 4 ordered pattern turns it (the post pass averages it away).
// A sample far from its pixel reads the depth mips (shaders/ao_depth_mips.glsl); the pixel and its neighbours for
// the normal always read the full-size depth.
// Each texel holds the term with the pixel's depth (shaders/ao_pack.glsl), for that average.
// At half size (display.ao_half; shaders/ao_half.glsl) a texel works out the AO of the scene pixel it stands for, on
// the full-size depth, its spiral turned by the texel's cell of the pattern.

layout(set = 0, binding = 0) uniform sampler2D depth_map;
layout(set = 0, binding = 1) uniform sampler2D mip_map; // shaders/ao_depth_mips.frag: view depth, 0 the sky

layout(push_constant) uniform Push {
    vec4 projection; // tan_half_x, tan_half_y, depth terms (view depth = w / (d + z))
    vec4 params;     // radius (world units), intensity, max radius in pixels, horizon phase plus one (0 for spiral)
    vec4 options;    // x: the mips' bias (kAoMipBiasOff or more: none); y: 1 for the reference (every turn);
                     // z: the highest mip level a sample reads (0 none); w: 1 at half size (ao_half.glsl)
} pc;

layout(location = 0) out uint o_ao;

const int kSamples = 12;
const float kTurns = 7.0;
const float kTau = 6.2831853;
const int kPatternTurns = 16; // the 4 x 4 pattern's turns of the spiral

ivec2 g_size;

vec3 view_pos_at(ivec2 p, float z) {
    vec2 ndc = (vec2(p) + 0.5) / vec2(g_size) * 2.0 - 1.0;
    // The viewport is flipped: row 0 is the top of the view.
    return vec3(ndc.x * pc.projection.x * z, -ndc.y * pc.projection.y * z, -z);
}

vec3 view_pos(ivec2 p, float d) {
    return view_pos_at(p, pc.projection.w / (d + pc.projection.z));
}

vec3 view_pos_clamped(ivec2 p) {
    ivec2 q = clamp(p, ivec2(0), g_size - 1);
    return view_pos(q, texelFetch(depth_map, q, 0).r);
}

// The horizon along one direction: x with every occluder taken as solid, y with what stands well in front of the
// surface let through, as a grass blade is (gtao mixes the two). `turns` counts how often the depth changes direction
// between the samples, which it does over grass and hardly ever over walls and ground.
vec2 horizon(ivec2 p, vec2 step_dir, float radius, vec3 P, vec3 V, vec3 n, float bias, inout float turns) {
    vec2 highest = vec2(-1.0);
    float last_z = P.z, last_step = 0.0;
    for (int i = 1; i <= 4; ++i) {
        ivec2 q = p + ivec2(round(step_dir * (float(i * i) / 16.0)));
        if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, g_size)) || all(equal(q,p))) continue;
        float d = texelFetch(depth_map, q, 0).r;
        if (d <= 0.0) continue;
        vec3 delta = view_pos(q, d) - P;
        float d2 = dot(delta, delta);
        float step_z = P.z + delta.z - last_z;
        if (ao_turns(last_step, step_z, radius)) turns += 1.0;
        last_z += step_z;
        last_step = step_z;
        if (dot(n, delta) <= bias || d2 >= radius * radius) continue;
        float falloff = 1.0 - smoothstep(0.2, 1.0, d2 / (radius * radius));
        float ahead = max(dot(delta, V), 0.0) * kAoThinAhead;
        float thin = 1.0 - smoothstep(0.2, 1.0, (d2 + ahead * ahead) / (radius * radius));
        highest = max(highest, mix(vec2(-1.0), vec2(dot(delta, V) * inversesqrt(max(d2, 1e-8))), vec2(falloff, thin)));
    }
    return acos(clamp(highest, -1.0, 1.0));
}

float gtao(ivec2 p, vec3 P, vec3 n, float radius, float pixels, float angle, float bias) {
    vec3 V = normalize(-P);
    vec2 open = vec2(0.0);
    float turns = 0.0;
    for (int i = 0; i < 3; ++i) {
        float a = (angle + kTau * float(i)) / 6.0;
        vec2 axis = vec2(cos(a), sin(a));
        vec3 S = vec3(axis.x, -axis.y, 0.0);
        vec3 T = normalize(S - V * dot(S,V));
        vec2 projected = vec2(dot(n,V), dot(n,T));
        float weight = length(projected);
        if (weight < 1e-5) continue;
        float tilt = atan(projected.y, projected.x);
        vec2 left = horizon(p, -axis * pixels, radius, P, V, n, bias, turns);
        vec2 right = horizon(p, axis * pixels, radius, P, V, n, bias, turns);
        open += weight * vec2(ao_arc(-left.x, tilt) + ao_arc(right.x, tilt), ao_arc(-left.y, tilt) + ao_arc(right.y, tilt));
    }
    return clamp(mix(open.x, open.y, ao_thin_share(turns)) / 3.0, 0.0, 1.0);
}

// The occlusion summed over the spiral turned by `angle0`. A sample at least 2^mip_bias pixels out reads the mip
// texel over the pixel it asked for, and is placed at the pixel that texel holds: a real point a few pixels aside.
float spiral(ivec2 p, vec3 P, vec3 n, float r_px, float radius, float bias, float angle0, int mip_bias,
             int mip_levels) {
    float sum = 0.0;
    for (int i = 0; i < kSamples; ++i) {
        float a = (float(i) + 0.5) / float(kSamples);
        float theta = a * kTurns * kTau + angle0;
        ivec2 q = p + ivec2(round(vec2(cos(theta), sin(theta)) * (r_px * a)));
        if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, g_size))) continue;
        int level = ao_mip_level(r_px * a, mip_bias, mip_levels);
        vec3 s;
        if (level == 0) {
            float d = texelFetch(depth_map, q, 0).r;
            if (d <= 0.0) continue;
            s = view_pos(q, d);
        } else {
            ivec2 t = ao_mip_texel(q, level);
            float z = texelFetch(mip_map, ivec2(ao_mip_offset(level, g_size) + t.x, t.y), 0).r;
            if (z <= 0.0) continue;
            s = view_pos_at(ao_mip_source_pixel(t, level, g_size), z);
        }
        sum += ao_sample(s - P, n, radius, bias);
    }
    return sum;
}

void main() {
    g_size = textureSize(depth_map, 0);
    // The texel drawn; at half size it stands for scene pixel p, which everything below works on.
    ivec2 texel = ivec2(gl_FragCoord.xy);
    bool half_size = pc.options.w > 0.0;
    ivec2 p = half_size ? ao_half_pixel(texel) : texel;
    float depth = texelFetch(depth_map, p, 0).r;
    if (depth <= 0.0) { // the sky (reverse Z: cleared to 0)
        o_ao = ao_pack(1.0, 0.0);
        return;
    }
    vec3 P = view_pos(p, depth);
    float radius = pc.params.x;
    float r_px = min(radius / (-P.z * pc.projection.y) * 0.5 * float(g_size.y), pc.params.z);
    float fade = ao_close_fade(-P.z);
    if (r_px < 1.0 || fade <= 0.0) {
        o_ao = ao_pack(1.0, depth);
        return;
    }
    // Only reconstruct the normal where the kernel can affect the result.
    vec3 dx1 = view_pos_clamped(p + ivec2(1, 0)) - P, dx0 = P - view_pos_clamped(p - ivec2(1, 0));
    vec3 dy1 = view_pos_clamped(p + ivec2(0, 1)) - P, dy0 = P - view_pos_clamped(p - ivec2(0, 1));
    vec3 dx = abs(dx1.z) < abs(dx0.z) ? dx1 : dx0;
    vec3 dy = abs(dy1.z) < abs(dy0.z) ? dy1 : dy0;
    vec3 n = normalize(cross(dy, dx));
    if (dot(n, -P) < 0.0) n = -n;
    const float bayer[16] = float[](0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0, 3.0, 11.0, 1.0, 9.0, 15.0, 7.0, 13.0, 5.0);
    // At half size by the texel's cell, so every 4 x 4 block of texels holds all 16 turns.
    int cell = half_size ? ao_pattern_cell(texel) : (p.x & 3) + (p.y & 3) * 4;
    float angle0 = bayer[cell] / 16.0 * kTau;
    // Match the world-space kernel to the pixel-radius cap at close range.
    radius = ao_kernel_radius(radius, r_px, -P.z, pc.projection.y, float(g_size.y));
    float bias = 0.002 * -P.z;
    float visibility;
    if (pc.options.y > 0.0) {
        // The reference (the viewer's --ao-reference): every turn of the pattern at every pixel, from the full-size
        // depth alone; what the pattern and the post pass's 4 x 4 filter approximate.
        visibility = 0.0;
        for (int k = 0; k < kPatternTurns; ++k) {
            float turn = float(k) / float(kPatternTurns) * kTau;
            visibility += ao_visibility(spiral(p, P, n, r_px, radius, bias, turn, kAoMipBiasOff, 0), pc.params.y,
                                        float(kSamples));
        }
        visibility /= float(kPatternTurns);
    } else if (pc.params.w > 0.5) {
        angle0 += (pc.params.w - 1.0) * 2.39996;
        float visible = gtao(p, P, n, radius, r_px, angle0, bias);
        visibility = 1.0 - clamp((1.0 - visible) * pc.params.y * 0.25, 0.0, 1.0);
    } else {
        float sum = spiral(p, P, n, r_px, radius, bias, angle0, int(pc.options.x), int(pc.options.z));
        visibility = ao_visibility(sum, pc.params.y, float(kSamples));
    }
    o_ao = ao_pack(mix(1.0, visibility, fade), depth);
}
