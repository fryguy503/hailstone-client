#version 450

// Static placements only. Reflect the world in the water plane before projection.
layout(push_constant) uniform Push { mat4 vp; vec4 plane_slot; vec4 daylight; } pc;
layout(location = 0) in vec3 position;
layout(location = 2) in vec2 uv;
layout(location = 3) in vec4 color;
layout(location = 8) in vec4 row0;
layout(location = 9) in vec4 row1;
layout(location = 10) in vec4 row2;
layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec3 v_color;
layout(location = 2) out float v_height;

void main() {
    vec4 p = vec4(position, 1);
    vec3 world = vec3(dot(p, row0), dot(p, row1), dot(p, row2));
    v_height = world.z - pc.plane_slot.x;
    gl_Position = pc.vp * vec4(world, 1);
    v_uv = uv;
    v_color = color.rgb;
}
