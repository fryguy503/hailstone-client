// Terrain uses set 1. Actor and object draws bind the same frame's scene set at 2.
#ifndef LAMP_GRID_SET
#define LAMP_GRID_SET 2
#endif
// The camera the lamps' reach is measured from: the draw's push block's, or what the includer names.
#ifndef LAMP_GRID_CAMERA
#define LAMP_GRID_CAMERA pc.camera_pos.xyz
#endif
// The zone's lights for the modern lighting, per pixel (render/light_grid.h, ZoneRenderer::build).
struct LampConstantsGpu {
    vec4 zone; // the zone's lamp loop: rgb the linear colour (baked_to_linear), a the flicker (lamp_flicker)
    vec4 lit;  // local_lamps: rgb modern_light_linear of the colour x vision.w, a the radius squared (0 none)
};

#ifdef HAILSTONE_OPENGL
// OpenGL 3.3 has no storage buffers: the module holds the same bytes in two textures of uvec4 texels, 2048 across.
// zone_grid: the lights (with their header), the cells and the cells' light numbers, each from its own texel
// (zone_at.xyz). zone_frame, made anew each frame: the lamp constants from texel 0, the motion rows (zone_at.w) and
// the lamp shadow entries (lamp_shadows_at).
uniform highp usampler2D zone_grid;
uniform highp usampler2D zone_frame;
uniform uvec4 zone_at;
uniform uint lamp_shadows_at;
uvec4 zone_texel(highp usampler2D map, uint n) { return texelFetch(map, ivec2(int(n & 2047u), int(n >> 11u)), 0); }
#define LAMP_GRID uintBitsToFloat(zone_texel(zone_grid, zone_at.x))
#define LAMP_DIMS zone_texel(zone_grid, zone_at.x + 1u)
PointLightGpu lamp_light(uint i) {
    return PointLightGpu(uintBitsToFloat(zone_texel(zone_grid, zone_at.x + 2u + i * 2u)),
                         uintBitsToFloat(zone_texel(zone_grid, zone_at.x + 3u + i * 2u)));
}
#define LAMP_LIGHT(i) lamp_light(i)
uvec2 light_cell(uint i) {
    uvec4 t = zone_texel(zone_grid, zone_at.y + (i >> 1u));
    return (i & 1u) == 0u ? t.xy : t.zw;
}
#define LIGHT_CELL(i) light_cell(i)
#define LIGHT_INDEX(i) zone_texel(zone_grid, zone_at.z + ((i) >> 2u))[int((i) & 3u)]
#define LAMP_SHADOW(i) int(zone_texel(zone_frame, lamp_shadows_at + (uint(i) >> 2u))[int(uint(i) & 3u)])
#define SCENE_LIGHT_CONSTANT(i) uintBitsToFloat(zone_texel(zone_frame, uint(i)))
LampConstantsGpu lamp_constant(uint i) {
    uint at = uint(kMaxSceneLights) + i * 2u;
    return LampConstantsGpu(uintBitsToFloat(zone_texel(zone_frame, at)), uintBitsToFloat(zone_texel(zone_frame, at + 1u)));
}
#define LAMP_CONSTANT(i) lamp_constant(i)
#else
layout(std430, set = LAMP_GRID_SET, binding = 1) readonly buffer ZoneLights {
    vec4 grid;  // origin x, y, 1 / cell size
    uvec4 dims; // cells across, cells down, light count
    PointLightGpu lights[];
} zone_lights;
layout(std430, set = LAMP_GRID_SET, binding = 2) readonly buffer LightCells { uvec2 cells[]; } light_cells; // first, count
layout(std430, set = LAMP_GRID_SET, binding = 3) readonly buffer LightIndices { uint indices[]; } light_indices;
// Each zone light's shadowed entry this frame, -1 none (render::LampShadowEntries): the first entry whose slot.z holds
// the light's shadow key (color.w), found on the CPU so no pixel searches the entries.
layout(std430, set = LAMP_GRID_SET, binding = 5) readonly buffer LampShadows { int entries[]; } lamp_shadows;
// This frame's constants of each light, worked out once per light on the GPU with the same expressions as the pixels
// used (zone_lamps.comp), so no pixel repeats them: each scene light's linear colour (modern_light_linear), and each
// zone light's (LampConstantsGpu).
layout(std430, set = LAMP_GRID_SET, binding = 6) readonly buffer LampConstants {
    vec4 scene_lights[kMaxSceneLights]; // rgb
    LampConstantsGpu lamps[];
} lamp_constants;
#define LAMP_GRID zone_lights.grid
#define LAMP_DIMS zone_lights.dims
#define LAMP_LIGHT(i) zone_lights.lights[i]
#define LIGHT_CELL(i) light_cells.cells[i]
#define LIGHT_INDEX(i) light_indices.indices[i]
#define LAMP_SHADOW(i) lamp_shadows.entries[i]
#define SCENE_LIGHT_CONSTANT(i) lamp_constants.scene_lights[i]
#define LAMP_CONSTANT(i) lamp_constants.lamps[i]
#endif

// The half-precision builds are exclusively Metal. The dynamic mask follows the
// shadow entries in binding 5. Intersect one word at a time, then visit its set
// bits from low to high to preserve light order and the original shadow indices.
#ifdef HAILSTONE_HALF
struct DynamicLights {
    ivec3 offsets;
    uint remaining;
    int base;
};

DynamicLights dynamic_lights(bool bound, vec3 p, int n) {
    DynamicLights it = DynamicLights(ivec3(0), 0u, -1);
    if (bound && n >= 8 && all(lessThanEqual(abs(p), vec3(1048576.0)))) {
        int start = int(max(1u, LAMP_DIMS.z));
        int mode = LAMP_SHADOW(start);
        if (mode == n + 128) {
            ivec2 tile = ivec2(gl_FragCoord.xy) >> 4;
            if (all(lessThan(tile, ivec2(512)))) {
                it.offsets = ivec3(start + 1 + (tile + ivec2(0, 512)) * 4, -1);
                it.base = 0;
            }
        } else if (mode == n) {
            ivec3 slab = ivec3(floor(p * (1.0 / 16.0))) & 63;
            it.offsets = start + 1 + (slab + ivec3(0, 64, 128)) * 4;
            it.base = 0;
        }
    }
    return it;
}

int next_light(inout DynamicLights it, int sequential, int n) {
    if (it.base < 0) return sequential;
    while (it.remaining == 0u) {
        if (it.base >= n) return n;
        ivec3 at = it.offsets + (it.base >> 5);
        it.remaining = uint(LAMP_SHADOW(at.x) & LAMP_SHADOW(at.y));
        if (it.offsets.z >= 0) it.remaining &= uint(LAMP_SHADOW(at.z));
        it.base += 32;
    }
    int index = it.base - 32 + findLSB(it.remaining);
    it.remaining &= it.remaining - 1u;
    return index;
}
#define FOR_SCENE_LIGHTS(bound, p, n) \
    DynamicLights candidates = dynamic_lights(bound, p, n); \
    for (int i = next_light(candidates, 0, n); i < n; i = next_light(candidates, i + 1, n))
#else
#define FOR_SCENE_LIGHTS(bound, p, n) for (int i = 0; i < n; ++i)
#endif

// Scene light `l` (number `i`) into the sums as add_modern_scene_light adds it, with this frame's linear colour
// (zone_lamps.comp). Only where the zone's light grid is bound: ZoneRenderer::share_light_grid filled it this frame,
// from the scene block the characters' and objects' lighting is a copy of.
void add_prepared_scene_light(inout vec3 light, inout vec3 carried_sum, inout vec3 carried_top, vec4 carried, int i,
                              PointLightGpu l, float reach, vec3 p, vec3 sn, float wrap, sampler2DArrayShadow map,
                              vec4 params, vec3 shadow_p, vec3 shadow_n) {
    float dist2;
    float lambert = scene_light_facing(l, reach, p, sn, wrap, dist2);
    if (lambert <= 0.0) return;
    vec3 c = modern_light_pooled(SCENE_LIGHT_CONSTANT(i).rgb, dist2, l.position_radius.w, lambert);
    add_shadowed_scene_light(light, carried_sum, carried_top, carried, i, l, c, map, params, shadow_p, shadow_n);
}

// The same for a character's pixel, `even` of the light's facing lifted to 1 (the add_modern_scene_light with `even`).
void add_prepared_scene_light(inout vec3 light, inout vec3 carried_sum, inout vec3 carried_top, vec4 carried, int i,
                              PointLightGpu l, float reach, vec3 p, vec3 sn, float wrap, sampler2DArrayShadow map,
                              vec4 params, vec3 shadow_p, vec3 shadow_n, float even) {
    float dist2;
    float lambert = scene_light_facing(l, reach, p, sn, wrap, dist2);
    if (dist2 >= reach) return;
    lambert = mix(lambert, 1.0, even);
    if (lambert <= 0.0) return;
    vec3 c = modern_light_pooled(SCENE_LIGHT_CONSTANT(i).rgb, dist2, l.position_radius.w, lambert);
    add_shadowed_scene_light(light, carried_sum, carried_top, carried, i, l, c, map, params, shadow_p, shadow_n);
}

uvec2 lamp_cell(vec3 p) {
    uvec4 dims = LAMP_DIMS;
    if (dims.x == 0u) return uvec2(0u);
    ivec2 c = ivec2(floor((p.xy - LAMP_GRID.xy) * LAMP_GRID.z));
    if (c.x < 0 || c.y < 0 || c.x >= int(dims.x) || c.y >= int(dims.y)) return uvec2(0u);
    uvec2 cell = LIGHT_CELL(uint(c.y) * dims.x + uint(c.x));
    if (cell.y == 0x80000000u) { // kLightSubgrid in light_grid.h
        vec2 z = uintBitsToFloat(LIGHT_CELL(cell.x));
        vec2 local = (p.xy - LAMP_GRID.xy) * LAMP_GRID.z - vec2(c);
        uvec2 xy = uvec2(clamp(local * 4.0, 0.0, 3.0));
        uint layer = uint(clamp((p.z - z.x) * z.y, 0.0, 7.0));
        cell = LIGHT_CELL(cell.x + 1u + layer * 16u + xy.y * 4u + xy.x);
    }
    return cell;
}

#ifndef TERRAIN_LAMP_GRID
// Static lights use the zone's shadow keys. The dynamic prefix keeps its preassigned slots.
vec3 local_lamps(vec3 p, vec3 normal, vec3 surface, float wrap) {
    vec3 light = vec3(0.0);
    if (lighting.vision.w <= 0.0) return light;
    uvec2 cell = lamp_cell(p);
    for (uint i = 0u; i < cell.y; ++i) {
        uint index = LIGHT_INDEX(cell.x + i);
        PointLightGpu lamp = LAMP_LIGHT(index);
        vec3 delta = lamp.position_radius.xyz - LAMP_GRID_CAMERA;
        float reach = lighting.carried.z + lamp.position_radius.w;
        if (dot(delta, delta) > reach * reach) continue;
        // point_light_modern of the lamp at vision.w of its colour, with this frame's linear colour and squared
        // radius (zone_lamps.comp). Facing away it adds nothing; a colour that came out 0 all the same adds 0.
        vec4 lit = LAMP_CONSTANT(index).lit;
        vec3 d = lamp.position_radius.xyz - p;
        float dist2 = dot(d, d);
        if (dist2 >= lit.a) continue;
        float lambert = modern_light_facing(d, dist2, surface, wrap);
        if (lambert <= 0.0) continue;
        vec3 rgb = modern_light_pooled(lit.rgb, dist2, lamp.position_radius.w, lambert);
        int slot = LAMP_SHADOW(index);
        light += rgb * point_shadow_at(point_map, lighting.point_shadow_params, slot, lamp.position_radius, p, normal);
    }
    return light;
}
#endif

#ifdef TERRAIN_LAMP_GRID
#define GRID_LIGHTING scene
#else
#define GRID_LIGHTING lighting
#endif

mat4 shadow_projection(int cascade) { return GRID_LIGHTING.shadow_view_proj[cascade]; }
vec3 point_shadow_data(int entry) {
    return vec3(GRID_LIGHTING.point_shadow_slot[entry].xy, GRID_LIGHTING.point_shadow_light[entry].w);
}

// Read the same irradiance grid for the zone, objects and actors. Reject
// samples behind the surface or farther away than a traced obstruction.
vec3 ray_bounce(vec3 p, vec3 normal) {
    float scale = GRID_LIGHTING.ray_origin.w;
    if (scale <= 0.0) return vec3(0);
    vec3 g = (p - GRID_LIGHTING.ray_origin.xyz) * scale;
    vec3 edge = min(g, vec3(4,4,2) - g);
    float fade = smoothstep(0.0, 0.6, min(edge.x, min(edge.y, edge.z)));
    if (fade == 0.0) return vec3(0);
    ivec3 base = ivec3(floor(g));
    vec3 sum = vec3(0);
    float weights = 0.0;
    for (int i = 0; i < 8; ++i) {
        ivec3 cell = base + ivec3(i & 1, (i >> 1) & 1, i >> 2);
        int at = 3 * (cell.x + 5*cell.y + 25*cell.z);
        vec3 delta = g - vec3(cell);
        vec3 d = mix(GRID_LIGHTING.ray_samples[at+2].xyz, GRID_LIGHTING.ray_samples[at+1].xyz, greaterThanEqual(delta, vec3(0)));
        vec3 margin = d - abs(delta) / scale;
        vec3 w = 1.0 - abs(delta);
        float facing = 1.0 - smoothstep(0.0, 0.35, dot(delta, normal));
        float weight = w.x*w.y*w.z * facing * smoothstep(-1.0, 1.0, min(margin.x, min(margin.y, margin.z)));
        sum += GRID_LIGHTING.ray_samples[at].rgb * weight;
        weights += weight;
    }
    return fade * min(vec3(0.18), 0.65 * sum / max(weights, 0.25));
}
#undef GRID_LIGHTING
