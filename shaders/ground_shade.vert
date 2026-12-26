#version 450

// The soft shade under characters: one quad per character over the part of the
// picture its shade can reach (src/render/ground_shade.cpp works out the rectangle).

layout(location = 0) in vec4 i_rect;  // clip x, y from (xy) to (zw); +y is up (the viewport is flipped)
layout(location = 1) in vec4 i_feet;  // view space; w the body's radius
layout(location = 2) in vec4 i_shape; // x its height, y the strength

layout(location = 0) flat out vec4 o_feet;
layout(location = 1) flat out vec4 o_shape;

void main() {
    // Two triangles: corners 0 1 2, 2 1 3.
    const vec2 corners[6] = vec2[](vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(0.0, 1.0), vec2(0.0, 1.0), vec2(1.0, 0.0),
                                   vec2(1.0, 1.0));
    gl_Position = vec4(mix(i_rect.xy, i_rect.zw, corners[gl_VertexIndex]), 0.0, 1.0);
    o_feet = i_feet;
    o_shape = i_shape;
}
