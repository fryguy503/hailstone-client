// Trilinear baked radiance for moving meshes. At the grid boundary and in
// empty cells keep the eased player probe, including its no-data sentinel.
vec4 local_probe(vec3 p) {
    vec4 fallback = lighting.probe;
    if (lighting.detail.x < 0.5 || lighting.local_origin.w == 0.0) return fallback;
    vec3 g = (p - lighting.local_origin.xyz) * lighting.local_origin.w;
    // Fade relative to the moving eye inside the overlap shared by
    // consecutive grids. Moving the grid by a cell must not pop the light.
    vec3 distance_cells = abs(p - lighting.camera.xyz) * lighting.local_origin.w;
    vec3 edge = vec3(2.5, 2.5, 0.5) - distance_cells;
    float weight = smoothstep(0.0, 0.4, min(edge.x, min(edge.y, edge.z)));
    if (weight == 0.0) return fallback;
    g = clamp(g, vec3(0.0), vec3(5.9999, 5.9999, 1.9999));
    ivec3 cell = ivec3(floor(g));
    int start = cell.x + 7 * cell.y + 49 * cell.z;
    vec3 t = fract(g);
    vec4 sum = vec4(0.0);
    float covered = 0.0;
    for (int i = 0; i < 8; ++i) {
        ivec3 corner = ivec3(i & 1, (i >> 1) & 1, i >> 2);
        vec4 v = lighting.local_light[start + corner.x + 7 * corner.y + 49 * corner.z];
        vec3 w = mix(1.0 - t, t, vec3(corner));
        float a = v.w > 0.5 ? w.x * w.y * w.z : 0.0;
        sum += v * a;
        covered += a;
    }
    if (covered < 0.001) return fallback;
    // Missing data means open sky, never black with zero sky.
    if (fallback.w < 0.5) fallback = vec4(0, 0, 0, 2);
    return mix(fallback, sum / covered, weight * covered);
}
