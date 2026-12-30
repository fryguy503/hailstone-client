#version 450
#extension GL_GOOGLE_include_directive : require

#include "ground_shade_hull.glsl"

// The soft shade under characters, over the octagonal prism its reach lies in (shaders/ground_shade_hull.glsl).
// Drawn at the AO image's size with the same fragment shader.

layout(location = 0) in vec4 i_feet;  // view space; w the body's radius
layout(location = 1) in vec4 i_shape; // x its height, y the strength

layout(location = 0) flat out vec4 o_feet;
layout(location = 1) flat out vec4 o_shape;

layout(push_constant) uniform Push {
    vec4 projection; // tan_half_x, tan_half_y, depth terms (view depth = w / (d + z))
    vec4 up;         // the world's up in view space; w: 0 at full size, 1 at half size
    vec4 extent;     // the AO image's width and height in pixels
} pc;

void main() {
    // The world's up in the view, and two axes across it (any direction), e1 x e2 = up.
    const vec3 axis = normalize(pc.up.xyz);
    const vec3 helper = abs(axis.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    const vec3 e1 = normalize(cross(helper, axis));
    const vec3 e2 = cross(axis, e1);
    const float reach = kGroundShadeReachRadii * ground_shade_radius(i_feet.w, i_shape.x);
    const float margin =
        ground_shade_hull_margin(pc.projection.x, pc.projection.y, pc.extent.x, pc.extent.y, i_feet.xyz, reach);
    const vec3 corner =
        ground_shade_hull_corner(gl_VertexIndex, i_feet.xyz, i_feet.w, i_shape.x, margin, axis, e1, e2);
    // The depth terms' near value: the prism clips at the scene's near plane and has no far plane.
    const float near_depth = pc.projection.w / (1.0 + pc.projection.z);
    gl_Position = vec4(corner.x / pc.projection.x, corner.y / pc.projection.y, near_depth, -corner.z);
    o_feet = i_feet;
    o_shape = i_shape;
}
