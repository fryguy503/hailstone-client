// The characters' textures (render/actor_renderer.cpp's descriptor array, set 0 binding 3) and how the actor shaders
// read one: ACTOR_TEXTURE(i) for a built-in's sampler, ACTOR_IMAGE(i) for a helper's ACTOR_MAP parameter, which it reads
// through ACTOR_SAMPLED(map). With HAILSTONE_ACTOR_IMAGES (the Direct3D 12 module, cmake/D3D12Shaders.cmake) they are an
// array of that many images (rhi::Actors::kMaxTextures) with one sampler, binding 4: Direct3D 12 has no array of
// combined samplers, and a fixed array is a fixed range of the module's root signature. Without it, each shader
// declares `textures` itself where it always has, so the Vulkan renderer's SPIR-V is unchanged.
#ifndef HAILSTONE_ACTOR_TEXTURES_GLSL
#define HAILSTONE_ACTOR_TEXTURES_GLSL

#ifdef HAILSTONE_OPENGL
// OpenGL 3.3 and WebGL 2 have no array of samplers to index by a slot: the module binds each draw's textures by role
// to actor_t0..actor_t6 (colour, second, native, environment, coverage, pack normal, pack roughness).
uniform sampler2D actor_t0, actor_t1, actor_t2, actor_t3, actor_t4, actor_t5, actor_t6;
#define ACTOR_MAP sampler2D
#define ACTOR_IMAGE(i) actor_t0
#define ACTOR_COLOUR_IMAGE(i) actor_t0
#define ACTOR_SECOND_IMAGE(i) actor_t1
#define ACTOR_SAMPLED(map) map
#define ACTOR_TEXTURE(i) actor_t3
#define ACTOR_COLOUR(i) actor_t0
#define ACTOR_SECOND(i) actor_t1
#define ACTOR_NATIVE(i) actor_t2
#define ACTOR_ENVIRONMENT(i) actor_t3
#define ACTOR_COVERAGE(i) actor_t4
#define ACTOR_NORMAL(i) actor_t5
#define ACTOR_ROUGH(i) actor_t6
#else
#ifdef HAILSTONE_ACTOR_IMAGES
layout(set = 0, binding = 3) uniform texture2D actor_images[HAILSTONE_ACTOR_IMAGES];
layout(set = 0, binding = 4) uniform sampler actor_sampler;
#define ACTOR_MAP texture2D
#define ACTOR_IMAGE(i) actor_images[i]
#define ACTOR_SAMPLED(map) sampler2D(map, actor_sampler)
#else
#define ACTOR_MAP sampler2D
#define ACTOR_IMAGE(i) textures[i]
#define ACTOR_SAMPLED(map) map
#endif
#define ACTOR_TEXTURE(i) ACTOR_SAMPLED(ACTOR_IMAGE(i))
#define ACTOR_COLOUR_IMAGE(i) ACTOR_IMAGE(i)
#define ACTOR_SECOND_IMAGE(i) ACTOR_IMAGE(i)
#define ACTOR_COLOUR(i) ACTOR_TEXTURE(i)
#define ACTOR_SECOND(i) ACTOR_TEXTURE(i)
#define ACTOR_NATIVE(i) ACTOR_TEXTURE(i)
#define ACTOR_ENVIRONMENT(i) ACTOR_TEXTURE(i)
#define ACTOR_COVERAGE(i) ACTOR_TEXTURE(i)
#define ACTOR_NORMAL(i) ACTOR_TEXTURE(i)
#define ACTOR_ROUGH(i) ACTOR_TEXTURE(i)
#endif

#endif
