#version 450

// The fog past the zone's edge (render/zone_fog.h) over the scene: shaders/zone_fog.frag's half-size result, each
// scene pixel taking its four nearest texels by their bilinear weights times how close the depth each was marched to
// is to the pixel's own, so the fog stays off a near object's edge against far fogged land. Blended over the scene:
// rgb the fog's light added, the scene times a.

layout(set = 0, binding = 0) uniform sampler2D depth_map; // the scene's depth (sample 0), reverse Z
layout(set = 0, binding = 1) uniform sampler2D fog;       // zone_fog.frag's: texel q along scene pixel 2q's line

layout(push_constant) uniform Push {
    vec4 depth; // x, y: view depth = y / (d + x); z: the view depth up to which nothing is fogged
} pc;

layout(location = 0) out vec4 o_color;

// render/zone_fog.h kZoneFogUpTolerance: depths within about this share of the pixel's own count nearly alike;
// further off, a texel's weight falls with it (render::zone_fog_up_weights).
const float kTolerance = 0.02;

float view_depth(float d) { return pc.depth.y / (d + pc.depth.x); }

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 full = textureSize(depth_map, 0);
    ivec2 top = textureSize(fog, 0) - 1;
    float z = view_depth(texelFetch(depth_map, p, 0).r);
    if (z <= pc.depth.z) discard; // inside the clear distance: nothing to add, and no texel to read
    // Texel q stands at scene pixel 2q: p lies at p / 2 among them.
    ivec2 base = p >> 1;
    vec2 f = vec2(p & 1) * 0.5;
    vec4 sum = vec4(0.0);
    float total = 0.0;
    for (int i = 0; i < 4; ++i) {
        ivec2 o = ivec2(i & 1, i >> 1);
        ivec2 q = min(base + o, top);
        float zq = view_depth(texelFetch(depth_map, min(q * 2, full - 1), 0).r);
        vec2 b = mix(1.0 - f, f, vec2(o));
        float e = kTolerance + abs(zq - z) / max(z, 1.0);
        float w = b.x * b.y / (e * e);
        sum += texelFetch(fog, q, 0) * w;
        total += w;
    }
    vec4 c = sum / total; // total > 0: one texel has bilinear weight >= 0.25
    if (c.a >= 0.999) discard; // nothing to add
    o_color = c;
}
