#version 450

layout(set = 0, binding = 0) uniform sampler2D hud;
layout(location = 0) out vec4 o_color;

void main() {
    // Same-sized render targets. The premultiplied colour blends over the live scene and its world overlays.
    vec4 color = texelFetch(hud, ivec2(gl_FragCoord.xy), 0);
    if (all(equal(color, vec4(0.0)))) discard;
    o_color = color;
}
