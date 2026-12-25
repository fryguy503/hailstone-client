// `real`: 16 bits in the builds with HAILSTONE_HALF, which only Metal's library takes (cmake/MetalShaders.cmake,
// docs/graphics.md "16-bit maths"), else a plain float. For colours, whose values and errors 16 bits hold; never for
// positions, distances or texture coordinates. The shader asks for the extension itself, at its head.
#ifndef HAILSTONE_HALF_GLSL
#define HAILSTONE_HALF_GLSL
#ifdef HAILSTONE_HALF
#define real float16_t
#define real3 f16vec3
#define real4 f16vec4
#else
#define real float
#define real3 vec3
#define real4 vec4
#endif
#endif
