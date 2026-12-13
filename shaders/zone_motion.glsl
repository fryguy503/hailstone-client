// The animated objects' motions (render/zone_renderer.cpp animate_instances): motion m's rows now at m * 6, a frame ago
// at m * 6 + 3. An animated object's instance names its first motion in normal_row[1].w, and each vertex its node in
// point_light.x (1 for the first motion, 0 for a vertex that stays still); the vertex goes through that motion before
// its placement.
int vertex_motion(float first, float node) {
    const int m = int(first + 0.5), n = int(node + 0.5);
    return m > 0 && n > 0 ? m + n - 1 : 0;
}
layout(set = 1, binding = 4) readonly buffer Motions {
    vec4 motion_rows[];
};

vec3 motion_point(vec3 p, int motion, int then) {
    if (motion <= 0) return p;
    const int at = motion * 6 + then * 3;
    return instance_point(p, motion_rows[at], motion_rows[at + 1], motion_rows[at + 2]);
}
