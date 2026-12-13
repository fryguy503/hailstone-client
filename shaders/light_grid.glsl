// Terrain uses set 1. Actor and object draws bind the same frame's scene set at 2.
#ifndef LAMP_GRID_SET
#define LAMP_GRID_SET 2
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
        vec3 delta = lamp.position_radius.xyz - pc.camera_pos.xyz;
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
