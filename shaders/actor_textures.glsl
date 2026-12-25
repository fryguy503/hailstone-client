// The characters' textures (render/actor_renderer.cpp's descriptor array, set 0 binding 3) and how the actor shaders
// read one: ACTOR_TEXTURE(i) for a built-in's sampler, ACTOR_IMAGE(i) for a helper's ACTOR_MAP parameter, which it reads
// through ACTOR_SAMPLED(map). With HAILSTONE_ACTOR_IMAGES (the Direct3D 12 module, cmake/D3D12Shaders.cmake) they are an
// array of that many images (rhi::Actors::kMaxTextures) with one sampler, binding 4: Direct3D 12 has no array of
// combined samplers, and a fixed array is a fixed range of the module's root signature. Without it, each shader
// declares `textures` itself where it always has, so the Vulkan renderer's SPIR-V is unchanged.
#ifndef HAILSTONE_ACTOR_TEXTURES_GLSL
#define HAILSTONE_ACTOR_TEXTURES_GLSL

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

#endif
