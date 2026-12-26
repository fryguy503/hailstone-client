// The target rings painted by the ground's own shaders (VkContext::set_ground_rings; docs/graphics.md "Tile memory").
// target_ring.frag needs the world's depth to find the ground, so the scene's rendering has to be split for it: on a
// GPU with tile memory that stores and loads the whole screen. Here the ground is the pixel at hand.

#include "ring_look.glsl"

// 1 for the opaque pipelines. 2 for the blended ones: there only the ground's own detail layers take the ring, for what
// else is drawn see-through lies over it. A layer blended over the ground with the ring on both is the decal over both.
layout(constant_id = 4) const int kGroundRings = 0;

const int kMaxGroundRings = 6; // VkContext::kMaxGroundRings

// render/vk_context.cpp's TemporalBlock, whose start only the motion builds read (motion.glsl).
layout(set = GROUND_RINGS_SET, binding = 5) uniform GroundRings {
    mat4 before[2];
    vec4 before_info;
    vec4 info; // x: how many
    vec4 rows[4 * kMaxGroundRings]; // render::ring_instance's: feet, colour, shape, cues
} ground_rings;

// `color` (linear, hazed) at `world` with the rings over it, as target_ring.frag's decal blends them. `layer`: a detail
// layer of the ground.
vec4 with_ground_rings(vec4 color, vec3 world, vec3 camera, vec4 haze, bool layer, out float mark) {
    mark = 0.0;
    if (kGroundRings == 0 || (kGroundRings == 2 && !layer)) return color;
    int count = int(ground_rings.info.x);
    if (count == 0) return color;
    vec3 n = cross(dFdx(world), dFdy(world));
    if (abs(n.z) <= 0.5 * length(n)) return color; // a wall
    for (int i = 0; i < count; ++i) {
        vec4 feet = ground_rings.rows[4 * i], shape = ground_rings.rows[4 * i + 2];
        vec3 d = world - feet.xyz;
        if (abs(d.z) >= shape.w || max(abs(d.x), abs(d.y)) > ring_reach(feet, shape)) continue;
        vec4 ring = ground_rings.rows[4 * i + 1], cues = ground_rings.rows[4 * i + 3];
        vec2 cover = ring_cover(d.xy, feet, shape, cues);
        float alpha = clamp(cover.y, 0.0, 1.0) * ring.a;
        if (alpha < 1e-3) continue;
        vec3 light = ring_light(to_linear(ring.rgb), cues, cover);
        alpha *= ring_through_haze(world - camera, haze);
#ifdef HAILSTONE_SCENE_MOTION
        // As target_ring.frag: history gives way to the ring's premultiplied colour, not the whole floor.
        mark = max(mark, reactive_of(vec4(light * alpha, alpha)));
#endif
        color.rgb = color.rgb * (1.0 - alpha) + light * alpha;
        // A decal hides this much of the opaque surface's AO share. A blended layer keeps its own coverage.
        if (kGroundRings == 1) color.a *= 1.0 - alpha;
    }
    return color;
}
