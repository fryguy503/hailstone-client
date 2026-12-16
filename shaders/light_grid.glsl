// Terrain uses set 1. Actor and object draws bind the same frame's scene set at 2.
#ifndef LAMP_GRID_SET
#define LAMP_GRID_SET 2
#endif
// The camera the lamps' reach is measured from: the draw's push block's, or what the includer names.
#ifndef LAMP_GRID_CAMERA
#define LAMP_GRID_CAMERA pc.camera_pos.xyz
#endif
// The zone's lights for the modern lighting, per pixel (render/light_grid.h, ZoneRenderer::build).
layout(std430, set = LAMP_GRID_SET, binding = 1) readonly buffer ZoneLights {
    vec4 grid;  // origin x, y, 1 / cell size
    uvec4 dims; // cells across, cells down, light count
    PointLightGpu lights[];
} zone_lights;
layout(std430, set = LAMP_GRID_SET, binding = 2) readonly buffer LightCells { uvec2 cells[]; } light_cells; // first, count
layout(std430, set = LAMP_GRID_SET, binding = 3) readonly buffer LightIndices { uint indices[]; } light_indices;

uvec2 lamp_cell(vec3 p) {
    uvec4 dims = zone_lights.dims;
    if (dims.x == 0u) return uvec2(0u);
    ivec2 c = ivec2(floor((p.xy - zone_lights.grid.xy) * zone_lights.grid.z));
    if (c.x < 0 || c.y < 0 || c.x >= int(dims.x) || c.y >= int(dims.y)) return uvec2(0u);
    uvec2 cell = light_cells.cells[uint(c.y) * dims.x + uint(c.x)];
    if (cell.y == 0x80000000u) { // kLightSubgrid in light_grid.h
        vec2 z = uintBitsToFloat(light_cells.cells[cell.x]);
        vec2 local = (p.xy - zone_lights.grid.xy) * zone_lights.grid.z - vec2(c);
        uvec2 xy = uvec2(clamp(local * 4.0, 0.0, 3.0));
        uint layer = uint(clamp((p.z - z.x) * z.y, 0.0, 7.0));
        cell = light_cells.cells[cell.x + 1u + layer * 16u + xy.y * 4u + xy.x];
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
        PointLightGpu lamp = zone_lights.lights[light_indices.indices[cell.x + i]];
        vec3 delta = lamp.position_radius.xyz - LAMP_GRID_CAMERA;
        float reach = lighting.carried.z + lamp.position_radius.w;
        if (dot(delta, delta) > reach * reach) continue;
        lamp.color.rgb *= lighting.vision.w;
        vec3 rgb = point_light_modern(lamp, p, surface, wrap);
        if (rgb == vec3(0.0)) continue;
        int slot = point_shadow_keyed(lighting.point_shadow_slot, lighting.point_shadow_params, lamp.color.w);
        light += rgb * point_shadow_at(point_map, lighting.point_shadow_light, lighting.point_shadow_slot,
                                       lighting.point_shadow_params, slot, lamp.position_radius, p, normal);
    }
    return light;
}
#endif

// Read the same irradiance grid for the zone, objects and actors. Reject
// samples behind the surface or farther away than a traced obstruction.
#ifdef TERRAIN_LAMP_GRID
#define PROBES scene
#else
#define PROBES lighting
#endif
vec3 ray_bounce(vec3 p, vec3 normal) {
    float scale = PROBES.ray_origin.w;
    if (scale <= 0.0) return vec3(0);
    vec3 g = (p - PROBES.ray_origin.xyz) * scale;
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
        vec3 d = mix(PROBES.ray_samples[at+2].xyz, PROBES.ray_samples[at+1].xyz, greaterThanEqual(delta, vec3(0)));
        vec3 margin = d - abs(delta) / scale;
        vec3 w = 1.0 - abs(delta);
        float facing = 1.0 - smoothstep(0.0, 0.35, dot(delta, normal));
        float weight = w.x*w.y*w.z * facing * smoothstep(-1.0, 1.0, min(margin.x, min(margin.y, margin.z)));
        sum += PROBES.ray_samples[at].rgb * weight;
        weights += weight;
    }
    return fade * min(vec3(0.18), 0.65 * sum / max(weights, 0.25));
}
#undef PROBES
