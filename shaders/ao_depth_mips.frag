#version 450
#extension GL_GOOGLE_include_directive : require

#include "ao_depth_mips.glsl"

// The AO's depth mips (shaders/ao_depth_mips.glsl): every level's texels in one pass, each straight from the scene's
// depth (one fetch per texel; no level reads another), as the view depth ao.frag's view_pos rebuilds, clamped so a
// half float holds it (ao_mip_stored_depth).

layout(set = 0, binding = 0) uniform sampler2D depth_map;

layout(push_constant) uniform Push {
    vec4 depth; // view depth = y / (d + x), reverse Z (as ao.frag's projection.zw)
} pc;

layout(location = 0) out float o_depth;

void main() {
    ivec2 full = textureSize(depth_map, 0);
    ivec2 a = ivec2(gl_FragCoord.xy);
    o_depth = 0.0; // the image's corners no level covers
    int x0 = 0;
    for (int level = 1; level <= kAoDepthMipLevels; ++level) {
        ivec2 size = ao_mip_size(level, full);
        if (a.x < x0 + size.x) {
            if (a.y < size.y) {
                float d = texelFetch(depth_map, ao_mip_source_pixel(ivec2(a.x - x0, a.y), level, full), 0).r;
                o_depth = ao_mip_stored_depth(d, pc.depth.xy);
            }
            return;
        }
        x0 += size.x;
    }
}
