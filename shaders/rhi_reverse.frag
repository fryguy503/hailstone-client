#version 450

// The portable draw stream uses conventional Z. Preserve both that depth
// for camera reprojection and a reverse-Z sample zero for the scene filters.
#ifdef HAILSTONE_MSAA_DEPTH
layout(binding = 0) uniform sampler2DMS scene_depth;
#else
layout(binding = 0) uniform sampler2D scene_depth;
#endif
layout(location = 0) out float reverse_z;

void main() {
    reverse_z = 1.0 - texelFetch(scene_depth, ivec2(gl_FragCoord.xy), 0).r;
}
