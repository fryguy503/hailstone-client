// The world objects' textures (render/object_renderer.cpp's descriptor array, set 0 binding 2) and how the object
// shaders read one: OBJECT_TEXTURE(i) is a sampler for slot i, and equipment_surface.glsl's ACTOR_TEXTURE the same.
// With HAILSTONE_OBJECT_IMAGES (the Direct3D 12 module, cmake/D3D12Shaders.cmake) they are an array of that many
// images with one sampler, binding 3: Direct3D 12 has no array of combined samplers, and a fixed array is a fixed range
// of the module's root signature. Without it they are the combined samplers they always were, declared here, so the
// Vulkan renderer's SPIR-V is unchanged.
#ifndef HAILSTONE_OBJECT_TEXTURES_GLSL
#define HAILSTONE_OBJECT_TEXTURES_GLSL

// The shaders read a texture by its role: OBJECT_BASE the part's picture, OBJECT_NATIVE the native map of EQG
// equipment, OBJECT_NORMAL and OBJECT_ROUGH a texture pack's maps, ACTOR_TEXTURE the environment map. Outside OpenGL
// each is OBJECT_TEXTURE(i) of the slot named. OpenGL 3.3 and WebGL 2 have no array of samplers to index by a slot
// (HAILSTONE_OPENGL): the module binds each draw's textures to a sampler for each role, and the argument is unused.
#ifdef HAILSTONE_OPENGL
uniform sampler2D object_t0, object_t1, object_t2, object_t3, object_t4;
#define OBJECT_BASE(i) object_t0
#define OBJECT_NATIVE(i) object_t1
#define OBJECT_NORMAL(i) object_t2
#define OBJECT_ROUGH(i) object_t3
#define ACTOR_TEXTURE(i) object_t4
#else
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
#define OBJECT_BASE(i) OBJECT_TEXTURE(i)
#define OBJECT_NATIVE(i) OBJECT_TEXTURE(i)
#define OBJECT_NORMAL(i) OBJECT_TEXTURE(i)
#define OBJECT_ROUGH(i) OBJECT_TEXTURE(i)
#endif

#endif
