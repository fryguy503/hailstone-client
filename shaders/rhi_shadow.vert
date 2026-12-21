#version 450

layout(location = 0) in vec3 position;
layout(location = 1) in vec2 uv;
layout(location = 2) in vec4 color;
layout(push_constant) uniform Draw { mat4 transform; } draw;
layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_color;

void main() {
    gl_Position = draw.transform * vec4(position, 1.0);
    v_uv = uv;
    v_color = color;
}
