// The world objects' textures (render/object_renderer.cpp's descriptor array, set 0 binding 2) and how the object
// shaders read one: OBJECT_TEXTURE(i) is a sampler for slot i, and equipment_surface.glsl's ACTOR_TEXTURE the same.
// With HAILSTONE_OBJECT_IMAGES (the Direct3D 12 module, cmake/D3D12Shaders.cmake) they are an array of that many
// images with one sampler, binding 3: Direct3D 12 has no array of combined samplers, and a fixed array is a fixed range
// of the module's root signature. Without it they are the combined samplers they always were, declared here, so the
// Vulkan renderer's SPIR-V is unchanged.
#ifndef HAILSTONE_OBJECT_TEXTURES_GLSL
#define HAILSTONE_OBJECT_TEXTURES_GLSL

#ifdef HAILSTONE_OBJECT_IMAGES
layout(set = 0, binding = 2) uniform texture2D object_images[HAILSTONE_OBJECT_IMAGES];
layout(set = 0, binding = 3) uniform sampler object_sampler;
#define OBJECT_TEXTURE(i) sampler2D(object_images[i], object_sampler)
#else
layout(set = 0, binding = 2) uniform sampler2D textures[];
#define OBJECT_TEXTURE(i) textures[i]
#endif
#ifndef ACTOR_TEXTURE
#define ACTOR_TEXTURE(i) OBJECT_TEXTURE(i)
#endif

#endif
