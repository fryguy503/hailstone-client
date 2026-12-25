// The zone's textures (render/zone_renderer.cpp's descriptor array, set 0 binding 0) and how the zone shaders read one:
// ZONE_TEXTURE(i) is a sampler for slot i. With HAILSTONE_ZONE_IMAGES (the Direct3D 12 module, cmake/D3D12Shaders.cmake)
// they are an array of that many images with one sampler, binding 1: Direct3D 12 has no array of combined samplers,
// and a fixed array is a fixed range of the module's root signature. Without it they are the combined samplers they
// always were, declared here, so the Vulkan renderer's SPIR-V is unchanged.
#ifndef HAILSTONE_ZONE_TEXTURES_GLSL
#define HAILSTONE_ZONE_TEXTURES_GLSL

// The reads themselves are macros: OpenGL 3.3 has no array of samplers to index by a slot, so its module
// (HAILSTONE_OPENGL) binds the draw's textures to samplers of their own and each read picks the one whose slot it names.
#ifdef HAILSTONE_OPENGL
#define dFdxFine dFdx // the fine ones came after GLSL 3.30
#define dFdyFine dFdy
uniform sampler2D zone_t0, zone_t1, zone_t2, zone_t3, zone_t4, zone_t5, zone_t6, zone_t7, zone_t8;
// The slots bound: [0] pc.tex; [1] pc.tex2.x, the normal and roughness maps and the height map; [2].x the mirror.
uniform uvec4 zone_slots[3];
#define ZONE_PICK(call)                                                                                                \
    if (i == zone_slots[0].x) return call(zone_t0);                                                                    \
    if (i == zone_slots[0].y) return call(zone_t1);                                                                    \
    if (i == zone_slots[0].z) return call(zone_t2);                                                                    \
    if (i == zone_slots[0].w) return call(zone_t3);                                                                    \
    if (i == zone_slots[1].x) return call(zone_t4);                                                                    \
    if (i == zone_slots[1].y) return call(zone_t5);                                                                    \
    if (i == zone_slots[1].z) return call(zone_t6);                                                                    \
    if (i == zone_slots[1].w) return call(zone_t7);                                                                    \
    return call(zone_t8);
vec4 ZONE_SAMPLE(uint i, vec2 uv) {
#define ZONE_CALL(s) texture(s, uv)
    ZONE_PICK(ZONE_CALL)
#undef ZONE_CALL
}
vec4 ZONE_SAMPLE_BIAS(uint i, vec2 uv, float bias) {
#define ZONE_CALL(s) texture(s, uv, bias)
    ZONE_PICK(ZONE_CALL)
#undef ZONE_CALL
}
vec4 ZONE_LOD(uint i, vec2 uv, float lod) {
#define ZONE_CALL(s) textureLod(s, uv, lod)
    ZONE_PICK(ZONE_CALL)
#undef ZONE_CALL
}
vec4 ZONE_GRAD(uint i, vec2 uv, vec2 dx, vec2 dy) {
#define ZONE_CALL(s) textureGrad(s, uv, dx, dy)
    ZONE_PICK(ZONE_CALL)
#undef ZONE_CALL
}
ivec2 ZONE_SIZE(uint i, int lod) {
#define ZONE_CALL(s) textureSize(s, lod)
    ZONE_PICK(ZONE_CALL)
#undef ZONE_CALL
}
vec4 ZONE_FETCH(uint i, ivec2 cell, int lod) {
#define ZONE_CALL(s) texelFetch(s, cell, lod)
    ZONE_PICK(ZONE_CALL)
#undef ZONE_CALL
}
#else
#define ZONE_SAMPLE(i, uv) texture(ZONE_TEXTURE(nonuniformEXT(i)), uv)
#define ZONE_SAMPLE_BIAS(i, uv, bias) texture(ZONE_TEXTURE(nonuniformEXT(i)), uv, bias)
#define ZONE_LOD(i, uv, lod) textureLod(ZONE_TEXTURE(nonuniformEXT(i)), uv, lod)
#define ZONE_GRAD(i, uv, dx, dy) textureGrad(ZONE_TEXTURE(nonuniformEXT(i)), uv, dx, dy)
#define ZONE_SIZE(i, lod) textureSize(ZONE_TEXTURE(nonuniformEXT(i)), lod)
#define ZONE_FETCH(i, cell, lod) texelFetch(ZONE_TEXTURE(nonuniformEXT(i)), cell, lod)
#endif

#ifdef HAILSTONE_OPENGL
#elif defined(HAILSTONE_ZONE_IMAGES)
layout(set = 0, binding = 0) uniform texture2D zone_images[HAILSTONE_ZONE_IMAGES];
layout(set = 0, binding = 1) uniform sampler zone_sampler;
#define ZONE_TEXTURE(i) sampler2D(zone_images[i], zone_sampler)
#ifdef HAILSTONE_FXC
// Nearly every slot the zone's shaders read comes from the push block or the Scene block, the same for the whole draw:
// in Direct3D 12's build those are not marked non-uniform (NonUniformResourceIndex), which may cost a loop round each
// read where the driver cannot see the index is the same across a wave. A slot that changes within a draw must keep
// the mark (Direct3D 12 leaves a non-uniform index without it undefined): zone.frag's ground layers take theirs per
// triangle (ground_table by v_flat), and read through zone_texture_varying, which lifts this around itself.
#define nonuniformEXT(i) (i)
#endif
#else
layout(set = 0, binding = 0) uniform sampler2D textures[];
#define ZONE_TEXTURE(i) textures[i]
#endif

#endif
