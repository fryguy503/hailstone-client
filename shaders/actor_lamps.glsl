// Character Lamp Light, Fast (render/actor_lamps.h; actor.frag kLampSum): the far zone lamps without a shadow summed
// per character on the CPU as order-2 spherical harmonics, the rest on a short list the pixel works out. Needs
// light_grid.glsl (its buffers, local_lamps) and actor_view.glsl (pc.bone_offset) first.

#ifndef HAILSTONE_OPENGL
// render::ActorLampRecord: x the bone offset it was made for, y the lamps listed; the summed lamps' harmonics (rgb,
// each times its zonal factor); the listed zone lights and the share of each the pixel works out.
struct ActorLampRecord {
    uvec4 header;
    vec4 harmonics[9];
    uvec4 lamps[4];
    vec4 shares[4];
};
#endif
// render::kActorLampSlots and kActorLampListed.
const uint kActorLampSlots = 65536u;
const uint kActorLampListed = 16u;
#ifdef HAILSTONE_OPENGL
#define ACTOR_LAMP(r) actor_lamp
#else
// For each bone offset its instance's record this frame (render::kNoActorLampRecord, past the records: none), then
// the records. Bound only by the scene's renderer; only the Fast pipelines read it.
layout(std430, set = 0, binding = 2) readonly buffer ActorLamps {
    uint record_of[kActorLampSlots];
    ActorLampRecord records[];
} actor_lamps;
#define ACTOR_LAMP(r) actor_lamps.records[r]
#endif

// Zone light `index` (`lamp`) at a pixel at `p`: local_lamps' work for one lamp (point_light_modern of the lamp at
// vision.w of its colour, with this frame's linear colour and squared radius from zone_lamps.comp, past its shadow),
// without its camera reach (the CPU tested it). A copy rather than a function local_lamps shares: called from
// local_lamps' loop the shared function cost the Exact pipelines 14 instructions.
vec3 actor_listed_lamp(uint index, PointLightGpu lamp, vec3 p, vec3 normal, vec3 surface, float wrap) {
    vec4 lit = LAMP_CONSTANT(index).lit;
    vec3 d = lamp.position_radius.xyz - p;
    float dist2 = dot(d, d);
    if (dist2 >= lit.a) return vec3(0.0);
    float lambert = modern_light_facing(d, dist2, surface, wrap);
    if (lambert <= 0.0) return vec3(0.0);
    vec3 rgb = modern_light_pooled(lit.rgb, dist2, lamp.position_radius.w, lambert);
    int slot = LAMP_SHADOW(index);
    return rgb * point_shadow_at(point_map, lighting.point_shadow_params, slot, lamp.position_radius, p, normal);
}

// The summed lamps' light for a surface of normal `n` (unit length): the harmonics weighted by their basis at `n`
// (render::actor_lamp_basis, actor_lamp_far_at).
vec3 actor_lamp_far(uint r, vec3 n) {
    const float kY00 = 0.282095, kY1 = 0.488603, kY2Cross = 1.092548, kY20 = 0.315392, kY22 = 0.546274;
    return ACTOR_LAMP(r).harmonics[0].rgb * kY00 +
           ACTOR_LAMP(r).harmonics[1].rgb * (kY1 * n.y) +
           ACTOR_LAMP(r).harmonics[2].rgb * (kY1 * n.z) +
           ACTOR_LAMP(r).harmonics[3].rgb * (kY1 * n.x) +
           ACTOR_LAMP(r).harmonics[4].rgb * (kY2Cross * n.x * n.y) +
           ACTOR_LAMP(r).harmonics[5].rgb * (kY2Cross * n.y * n.z) +
           ACTOR_LAMP(r).harmonics[6].rgb * (kY20 * (3.0 * n.z * n.z - 1.0)) +
           ACTOR_LAMP(r).harmonics[7].rgb * (kY2Cross * n.x * n.z) +
           ACTOR_LAMP(r).harmonics[8].rgb * (kY22 * (n.x * n.x - n.y * n.y));
}

// local_lamps' light from this draw's record: the summed lamps (never below 0: the harmonics can ring a little negative
// behind a lone lamp, where local_lamps gives 0), then the listed lamps at their shares. The record's lamps
// passed local_lamps' camera reach on the CPU. An instance without a record this frame takes local_lamps.
vec3 actor_lamps_summed(vec3 p, vec3 normal, vec3 surface, float wrap) {
    if (lighting.vision.w <= 0.0) return vec3(0.0);
#ifdef HAILSTONE_OPENGL
    uint r = 0u;
    if (actor_lamp.header.x != pc.bone_offset)
        return local_lamps(p, normal, surface, wrap);
#else
    uint r = actor_lamps.record_of[min(pc.bone_offset, kActorLampSlots - 1u)];
    if (r >= uint(actor_lamps.records.length()) || actor_lamps.records[r].header.x != pc.bone_offset)
        return local_lamps(p, normal, surface, wrap);
#endif
    vec3 light = max(actor_lamp_far(r, surface), vec3(0.0));
    uint count = min(ACTOR_LAMP(r).header.y, kActorLampListed);
    for (uint i = 0u; i < count; ++i) {
        uint index = ACTOR_LAMP(r).lamps[i >> 2u][i & 3u];
        float share = ACTOR_LAMP(r).shares[i >> 2u][i & 3u];
        light += share * actor_listed_lamp(index, LAMP_LIGHT(index), p, normal, surface, wrap);
    }
    return light;
}
