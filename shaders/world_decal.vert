#version 450

// One quad around the projected bounds. The floor itself is recovered from the
// depth snapshot, so the quad's triangles need no height samples.
layout(location = 0) in vec4 i_bounds;      // xy minimum, zw maximum, in NDC
layout(location = 1) in vec4 i_placement;   // origin xy, normalized forward xy
layout(location = 2) in vec4 i_dimensions;  // radius, inner radius, half length, half width
layout(location = 3) in vec4 i_surface;     // min/max Z, half angle, edge width
layout(location = 4) in vec4 i_fill;
layout(location = 5) in vec4 i_edge;
layout(location = 6) in uvec2 i_style;      // shape and style flags
layout(location = 7) in float i_progress;

layout(location = 0) flat out vec4 v_placement;
layout(location = 1) flat out vec4 v_dimensions;
layout(location = 2) flat out vec4 v_surface;
layout(location = 3) flat out vec4 v_fill;
layout(location = 4) flat out vec4 v_edge;
layout(location = 5) flat out uvec2 v_style;
layout(location = 6) flat out float v_progress;

void main() {
    const vec2 quad[6] = vec2[6](vec2(0, 0), vec2(1, 0), vec2(0, 1),
                                 vec2(0, 1), vec2(1, 0), vec2(1, 1));
    gl_Position = vec4(mix(i_bounds.xy, i_bounds.zw, quad[gl_VertexIndex]), 0.0, 1.0);
    v_placement = i_placement;
    v_dimensions = i_dimensions;
    v_surface = i_surface;
    v_fill = i_fill;
    v_edge = i_edge;
    v_style = i_style;
    v_progress = i_progress;
}
