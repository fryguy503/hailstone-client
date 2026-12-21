#version 450

layout(constant_id = 0) const bool cutout = false;
layout(set = 0, binding = 0) uniform sampler2D diffuse;

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 0) out vec4 o_color;

void main() {
    vec4 color = texture(diffuse, v_uv) * v_color;
    if (cutout && color.a < 0.5) discard;
    o_color = color;
}
