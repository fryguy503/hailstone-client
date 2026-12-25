// The zone's fog at a scene pixel from zone_fog.frag's half-size result (sampler `fog`: texel q along scene pixel
// 2q's line): the pixel's four nearest texels by their bilinear weights times how close the depth each was marched to
// (sampler `depth_map`, reverse Z) is to the pixel's own, so the fog stays off a near object's edge against far
// fogged land. rgb: the fog's light, added; a: what the scene is multiplied by.

// render/zone_fog.h kZoneFogUpTolerance: depths within about this share of the pixel's own count nearly alike;
// further off, a texel's weight falls with it (render::zone_fog_up_weights).
const float kFogTolerance = 0.02;

float fog_view_depth(float d, vec2 terms) { return terms.y / (d + terms.x); }

// depth: view depth = y / (d + x); z: the view depth up to which nothing is fogged.
vec4 zone_fog_over(ivec2 p, vec3 depth) {
    float z = fog_view_depth(texelFetch(depth_map, p, 0).r, depth.xy);
    if (z <= depth.z) return vec4(0.0, 0.0, 0.0, 1.0); // inside the clear distance: no texel to read
    ivec2 full = textureSize(depth_map, 0);
    ivec2 top = textureSize(fog, 0) - 1;
    // Texel q stands at scene pixel 2q: p lies at p / 2 among them.
    ivec2 base = p >> 1;
    vec2 f = vec2(p & 1) * 0.5;
    vec4 sum = vec4(0.0);
    float total = 0.0;
    for (int i = 0; i < 4; ++i) {
        ivec2 o = ivec2(i & 1, i >> 1);
        ivec2 q = min(base + o, top);
        float zq = fog_view_depth(texelFetch(depth_map, min(q * 2, full - 1), 0).r, depth.xy);
        vec2 b = mix(1.0 - f, f, vec2(o));
        float e = kFogTolerance + abs(zq - z) / max(z, 1.0);
        float w = b.x * b.y / (e * e);
        sum += texelFetch(fog, q, 0) * w;
        total += w;
    }
    return sum / total; // total > 0: one texel has bilinear weight >= 0.25
}
