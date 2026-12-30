#include "render/ao_half_extent.h"
#include "render/rhi.h"
#include "render/opengl/shadow_stubs.h"
#include "render/sun_shafts.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "opengl/actor_frag_shader.h"
#include "opengl/actor_mirror_frag_shader.h"
#include "opengl/actor_mirror_vert_shader.h"
#include "opengl/actor_point_shadow_frag_shader.h"
#include "opengl/actor_point_shadow_vert_shader.h"
#include "opengl/actor_shadow_frag_shader.h"
#include "opengl/actor_shadow_vert_shader.h"
#include "opengl/actor_vert_shader.h"
#include "opengl/ao_shader.h"
#include "opengl/atmosphere_frag_shader.h"
#include "opengl/atmosphere_vert_shader.h"
#include "opengl/bloom_down_shader.h"
#include "opengl/bloom_up_shader.h"
#include "opengl/sky_cover_shader.h"
#include "opengl/sun_shafts_shader.h"
#include "opengl/cloud_noise_shader.h"
#include "opengl/clouds_shader.h"
#include "opengl/flora_frag_shader.h"
#include "opengl/flora_vert_shader.h"
#include "opengl/fsr_easu_shader.h"
#include "opengl/fsr_rcas_shader.h"
#include "opengl/hud_cache_shader.h"
#include "opengl/lawn_frag_shader.h"
#include "opengl/lawn_vert_shader.h"
#include "opengl/lighting_shader.h"
#include "opengl/object_frag_shader.h"
#include "opengl/object_mirror_frag_shader.h"
#include "opengl/object_mirror_vert_shader.h"
#include "opengl/object_point_shadow_frag_shader.h"
#include "opengl/object_point_shadow_vert_shader.h"
#include "opengl/object_shadow_frag_shader.h"
#include "opengl/object_shadow_vert_shader.h"
#include "opengl/object_vert_shader.h"
#include "opengl/particle_frag_shader.h"
#include "opengl/particle_vert_shader.h"
#include "opengl/post_shader.h"
#include "opengl/reverse_shader.h"
#include "opengl/ring_frag_shader.h"
#include "opengl/ring_vert_shader.h"
#include "opengl/smaa_blend_shader.h"
#include "opengl/smaa_common_shader.h"
#include "opengl/smaa_edges_shader.h"
#include "opengl/smaa_weights_shader.h"
#include "opengl/surface_shader.h"
#include "opengl/zone_depth_shader.h"
#include "opengl/zone_fog_shader.h"
#include "opengl/zone_fog_up_shader.h"
#include "opengl/zone_frag_shader.h"
#include "opengl/zone_mirror_frag_shader.h"
#include "opengl/zone_mirror_vert_shader.h"
#include "opengl/zone_point_shadow_frag_shader.h"
#include "opengl/zone_point_shadow_vert_shader.h"
#include "opengl/zone_shadow_frag_shader.h"
#include "opengl/zone_shadow_vert_shader.h"
#include "opengl/zone_vert_shader.h"

#if defined(__EMSCRIPTEN__)
#include <emscripten/html5_webgl.h>
#endif

#include "build_info.inc" // generated: this module's own stamp
#include "platform/opengl.h"

namespace hailstone::render::opengl {
namespace {
using namespace rhi;

#if defined(__EMSCRIPTEN__)
constexpr bool kWeb = true;
constexpr GLenum kContextLost = 0x9242; // CONTEXT_LOST_WEBGL
#else
constexpr bool kWeb = false;
constexpr GLenum kContextLost = GL_CONTEXT_LOST;
#define GL_APIENTRY APIENTRY
#endif
// EXT_texture_filter_anisotropic, which every desktop driver and browser has.
constexpr GLenum kMaxAnisotropy = 0x84FE, kMaxAnisotropyLimit = 0x84FF;

// The host requests a core profile before creating the SDL window. No GL library
// is linked into the client or module, including for GL 1.x entry points.
struct Functions {
#if defined(__EMSCRIPTEN__)
#define GL_ENTRY(name) decltype(&gl##name) name = &gl##name // the browser's: part of the program
#else
#define GL_ENTRY(name) decltype(&gl##name) name = platform::OpenGLContext::procedure<decltype(&gl##name)>("gl" #name)
#endif
    GL_ENTRY(GetIntegerv);
    GL_ENTRY(GetError);
    GL_ENTRY(CreateShader);
    GL_ENTRY(ShaderSource);
    GL_ENTRY(CompileShader);
    GL_ENTRY(GetShaderiv);
    GL_ENTRY(GetShaderInfoLog);
    GL_ENTRY(DeleteShader);
    GL_ENTRY(CreateProgram);
    GL_ENTRY(AttachShader);
    GL_ENTRY(LinkProgram);
    GL_ENTRY(DeleteProgram);
    GL_ENTRY(GetProgramiv);
    GL_ENTRY(GetProgramInfoLog);
    GL_ENTRY(UseProgram);
    GL_ENTRY(GetUniformLocation);
    GL_ENTRY(Uniform1i);
    GL_ENTRY(Uniform1ui);
    GL_ENTRY(Uniform2i);
    GL_ENTRY(Uniform4fv);
    GL_ENTRY(UniformMatrix4fv);
    GL_ENTRY(GenVertexArrays);
    GL_ENTRY(BindVertexArray);
    GL_ENTRY(EnableVertexAttribArray);
    GL_ENTRY(VertexAttribPointer);
    GL_ENTRY(GenBuffers);
    GL_ENTRY(BindBuffer);
    GL_ENTRY(BufferData);
    GL_ENTRY(DeleteBuffers);
    GL_ENTRY(ActiveTexture);
    GL_ENTRY(GenTextures);
    GL_ENTRY(BindTexture);
    GL_ENTRY(TexParameteri);
    GL_ENTRY(TexImage2D);
    GL_ENTRY(TexImage3D);
    GL_ENTRY(FramebufferTextureLayer);
    GL_ENTRY(DeleteTextures);
    GL_ENTRY(GenFramebuffers);
    GL_ENTRY(BindFramebuffer);
    GL_ENTRY(DeleteFramebuffers);
    GL_ENTRY(FramebufferTexture2D);
#if defined(__EMSCRIPTEN__)
    GL_ENTRY(DrawBuffers);
    GL_ENTRY(DrawElements);
#else
    GL_ENTRY(DrawBuffer);
    GL_ENTRY(DrawElementsBaseVertex);
#endif
    GL_ENTRY(ReadBuffer);
    GL_ENTRY(CheckFramebufferStatus);
    GL_ENTRY(GenRenderbuffers);
    GL_ENTRY(BindRenderbuffer);
    GL_ENTRY(DeleteRenderbuffers);
    GL_ENTRY(RenderbufferStorage);
    GL_ENTRY(RenderbufferStorageMultisample);
    GL_ENTRY(FramebufferRenderbuffer);
    GL_ENTRY(BlitFramebuffer);
    GL_ENTRY(Viewport);
    GL_ENTRY(Scissor);
    GL_ENTRY(Enable);
    GL_ENTRY(Disable);
    GL_ENTRY(ClearColor);
    GL_ENTRY(Clear);
    GL_ENTRY(DepthMask);
    GL_ENTRY(DepthFunc);
    GL_ENTRY(BlendFuncSeparate);
    GL_ENTRY(DrawArrays);
    GL_ENTRY(DrawArraysInstanced);
    GL_ENTRY(VertexAttribDivisor);
    GL_ENTRY(VertexAttribIPointer);
    GL_ENTRY(GetUniformBlockIndex);
    GL_ENTRY(UniformBlockBinding);
    GL_ENTRY(BindBufferBase);
    GL_ENTRY(GenSamplers);
    GL_ENTRY(BindSampler);
    GL_ENTRY(SamplerParameteri);
    GL_ENTRY(ReadPixels);
    // The zone (zone_passes.inc).
    GL_ENTRY(BufferSubData);
    GL_ENTRY(TexSubImage2D);
    GL_ENTRY(Uniform4uiv);
    GL_ENTRY(DrawElementsInstanced);
    GL_ENTRY(BindBufferRange);
    GL_ENTRY(ColorMask);
    GL_ENTRY(FrontFace);
    // The objects (object_passes.inc).
    GL_ENTRY(PolygonOffset);
#undef GL_ENTRY
};

// One draw range owns these settings. Start unknown after any other pass, without querying the driver.
// In WebGL each redundant call would also cross from WebAssembly into JavaScript.
struct RangeState {
    int culling = -1, writing = -1, blending = -1;
    GLenum winding = 0;
    bool overlay = false;

    void apply(const Functions& gl, bool cull, bool front_ccw, bool write_depth, int blend, bool ground = false) {
        if (culling != cull) {
            culling = cull;
            if (cull) gl.Enable(GL_CULL_FACE);
            else gl.Disable(GL_CULL_FACE);
        }
        // The picture is upside down for OpenGL, which reverses the winding.
        const GLenum front = front_ccw ? GL_CW : GL_CCW;
        if (cull && winding != front) {
            winding = front;
            gl.FrontFace(front);
        }
        if (writing != write_depth) {
            writing = write_depth;
            gl.DepthMask(write_depth ? GL_TRUE : GL_FALSE);
        }
        if (blending != blend || (blend && overlay != ground)) {
            if (!blend) gl.Disable(GL_BLEND);
            else {
                if (blending <= 0) gl.Enable(GL_BLEND);
                // Alpha holds the AO share. A ground overlay keeps what its base wrote.
                const GLenum kept = ground ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA;
                if (blend == 1) gl.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, kept);
                else gl.BlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, kept);
            }
            blending = blend;
            overlay = ground;
        }
    }
};

// RHI uses clip-space depth [0, w]. OpenGL 3.3 clips against [-w, w].
// Every pass draws upside down for OpenGL, whose first row is the bottom one. So each target holds its top row first,
// as with the other renderers, and the shared shaders need no flips. render() turns the picture over at the end.
constexpr char kVertex[] = R"(#version 330 core
layout(location = 0) in vec3 position;
layout(location = 1) in vec2 uv;
layout(location = 2) in vec4 tint;
layout(location = 3) in vec4 normalSky;
uniform mat4 transform;
uniform mat4 light;
uniform bool modern;
out vec2 coordinates;
out vec4 colour;
out vec3 worldPosition;
out vec4 normalAndSky;
flat out float surfaceKind;

void main() {
    vec4 clip = transform * vec4(position, 1.0);
    // As shaders/scene_clip.glsl.
    vec4 fromFar = vec4(transform[0].w - transform[0].z, transform[1].w - transform[1].z,
                        transform[2].w - transform[2].z, transform[3].w - transform[3].z);
    clip.z = clip.w - dot(fromFar, vec4(position, 1.0));
    gl_Position = vec4(clip.x, -clip.y, 2.0 * clip.z - clip.w, clip.w);
    coordinates = uv;
    worldPosition = position;
    normalAndSky = normalSky;
    surfaceKind = modern ? light[3].w : 0.0;
    if (surfaceKind == 10.0 || surfaceKind == 26.0) {
        vec4 p = vec4(position, 1.0);
        vec3 n = normalAndSky.xyz;
        worldPosition = vec3(dot(light[0], p), dot(light[1], p), dot(light[2], p));
        normalAndSky.xyz = vec3(dot(light[0].xyz, n), dot(light[1].xyz, n), dot(light[2].xyz, n));
    }
    if (surfaceKind > 0.0) {
        colour = tint;
        return;
    }
    float n = dot(normalSky.xyz, vec3(light[0].w, light[1].w, light[2].w));
    vec3 sky = light[0].rgb + light[2].rgb * max(n, 0.0) + light[3].rgb * max(-n, 0.0);
    colour = vec4(clamp(tint.rgb + light[1].rgb + normalSky.w * sky, 0.0, 1.0), tint.a);
}
)";

constexpr char kFragment[] = R"(#version 330 core
in vec2 coordinates;
in vec4 colour;
uniform sampler2D image;
uniform bool cutout;
out vec4 result;
void main() {
    result = texture(image, coordinates) * colour;
    if (cutout && result.a < 0.5) discard;
}
)";

constexpr char kShadowVertex[] = R"(#version 330 core
layout(location = 0) in vec3 position;
layout(location = 1) in vec2 uv;
layout(location = 2) in vec4 tint;
uniform mat4 transform;
out vec2 coordinates;
out float opacity;
void main() {
    vec4 clip = transform * vec4(position, 1.0);
    gl_Position = vec4(clip.x, -clip.y, 2.0 * clip.z - clip.w, clip.w);
    coordinates = uv;
    opacity = tint.a;
}
)";

constexpr char kShadowFragment[] = R"(#version 330 core
in vec2 coordinates;
in float opacity;
uniform sampler2D image;
uniform bool cutout;
void main() {
    if (cutout && texture(image, coordinates).a * opacity < 0.5) discard;
}
)";

#define HAILSTONE_SURFACE_FRAGMENT R"(
in vec2 coordinates;
in vec4 colour;
in vec3 worldPosition;
in vec4 normalAndSky;
flat in float surfaceKind;
uniform sampler2D image, mirrorMap;
uniform sampler2DArray shadowMap; // the sun's shadow map, one layer
uniform sampler2D cloudShade;
uniform bvec2 available;
uniform bool cutout;
uniform vec4 env[64];
uniform vec4 postSettings; // x: 1 with a cloud shade
out vec4 result;
#define HAILSTONE_CLOUD_SHADE
float readCloudShade(vec2 uv) { return textureLod(cloudShade, uv, 0.0).r; }
float readShadow(vec2 uv) { return available.x ? textureLod(shadowMap, vec3(uv, 0.0), 0.0).r : 1.0; }
#define HAILSTONE_MIRROR_COVERAGE
vec4 readCoveredMirror(vec2 uv) { return available.y ? textureLod(mirrorMap, uv, 0.0) : vec4(0.0); }
vec3 readWaterAverage() { return textureLod(image, vec2(0.5), 14.0).rgb; }
#ifdef HAILSTONE_WATER_CAPTURE
// The water draws over a copy of the scene behind it (its colour and depth).
uniform sampler2D sceneMap, sceneDepth;
uniform mat4 transform;
vec3 readScene(vec2 uv) { return textureLod(sceneMap, uv, 0.0).rgb; }
float readOpaqueDepth(vec2 uv) { return textureLod(sceneDepth, uv, 0.0).r; }
vec4 waterClip(vec4 p) { return transform * p; }
#define dFdxFine dFdx
#define dFdyFine dFdy
#else
vec3 readScene(vec2 uv) { return vec3(0.0); }
#endif
)" HAILSTONE_SURFACE_SHADER R"(
void main() {
    // Open air in the mirror stays clear: the water shader supplies the reflected sky.
    if (surfaceKind == 23.0) {
        result = vec4(0.0);
        return;
    }
    vec4 sampled = texture(image, coordinates);
    if (cutout && sampled.a * colour.a < 0.5) discard;
    result = surfaceKind > 0.0 ? shadeSurface(sampled, colour, worldPosition, normalAndSky, surfaceKind)
                               : sampled * colour;
    if (surfaceKind > 16.0) result.a = 1.0;
}
)"
constexpr char kSurfaceFragment[] = "#version 330 core\n" HAILSTONE_SURFACE_FRAGMENT;
constexpr char kWaterFragment[] = "#version 330 core\n#define HAILSTONE_WATER_CAPTURE\n" HAILSTONE_SURFACE_FRAGMENT;

constexpr char kPostVertex[] = R"(#version 330 core
out vec2 coordinates;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
    coordinates = p;
}
)";

constexpr char kPostFragment[] = R"(#version 330 core
in vec2 coordinates;
uniform sampler2D sceneMap, depthMap;
uniform vec4 env[64];
out vec4 result;
float readShadow(vec2 uv) { return texture(depthMap, uv).r; }
vec3 readMirror(vec2 uv) { return vec3(0.0); }
vec3 readWaterAverage() { return vec3(0.0); }
vec3 readScene(vec2 uv) { return texture(sceneMap, uv).rgb; }
)" HAILSTONE_SURFACE_SHADER R"(
void main() {
    result = vec4(finishScene(coordinates), 1.0);
}
)";

// The Vulkan renderer's own shaders for the flora, the lawn and the target ring (cmake/OpenGLShaders.cmake writes them
// for GLSL 3.30 and GLSL ES 3.00). Their clip space is the RHI's, so each vertex shader's main is called by one that
// turns it to this module's. The sky's scattering is marched at each pixel: no table here.
#define HAILSTONE_SHARED_SHADER                                                                                        \
    "#version 330 core\n#define HAILSTONE_OPENGL\n#define HAILSTONE_CONVENTIONAL_DEPTH\n"                              \
    "#define HAILSTONE_DISPLAY_CLASSIC\n#define HAILSTONE_SKY_MARCH_ONLY\n"
#define HAILSTONE_SHARED_VERTEX HAILSTONE_SHARED_SHADER                                                                \
    "vec4 unpack_unorm4x8(uint v) {\n"                                                                                 \
    "    return vec4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) / 255.0;\n"                                 \
    "}\n#define main shared_main\n"
// A pass over the whole target. textureGather and findMSB came after GLSL 3.30: the four texels that meet at `uv`, and
// the highest set bit.
#define HAILSTONE_SHARED_FILTER HAILSTONE_SHARED_SHADER                                                                \
    "uvec4 gather_corner(usampler2D map, vec2 uv) {\n"                                                                 \
    "    ivec2 size = textureSize(map, 0);\n"                                                                          \
    "    ivec2 high = ivec2(floor(uv * vec2(size) + 0.5)), low = max(high - 1, 0);\n"                                  \
    "    high = min(high, size - 1);\n"                                                                                \
    "    return uvec4(texelFetch(map, ivec2(low.x, high.y), 0).r, texelFetch(map, high, 0).r,\n"                       \
    "                 texelFetch(map, ivec2(high.x, low.y), 0).r, texelFetch(map, low, 0).r);\n"                       \
    "}\n"                                                                                                              \
    "int find_msb(int v) {\n    int bit = -1;\n    for (; v > 0; v >>= 1) ++bit;\n    return bit;\n}\n"
#define HAILSTONE_SHARED_VERTEX_END                                                                                    \
    "\n#undef main\nvoid main() {\n    shared_main();\n    gl_Position.y = -gl_Position.y;\n"                            \
    "    gl_Position.z = 2.0 * gl_Position.z - gl_Position.w;\n}\n"

void report(Error& error, const char* message) {
    std::snprintf(error.text, sizeof(error.text), "OpenGL: %s", message);
}

struct Storage {
    GLuint object = 0;
    BufferKind kind{};
    std::uint64_t count = 0;
};

struct Program {
    GLuint id = 0;
    GLint transform = -1, light = -1, cutout = -1, env = -1, available = -1, settings = -1;
};

// A shared shader's program: its uniform blocks are bound to the points below.
enum Block : GLuint { PushBlock, LightingBlock, FrameBlock, SkylineBlock, CloudsBlock, SceneBlock, InstancesBlock,
                      ActorViewBlock, kBlocks };
constexpr GLuint kFloraShadowUnit = 3, kFloraLampUnit = 4; // after the image, shadow and mirror units
constexpr GLuint kSceneUnit = 3, kSceneDepthUnit = 4, kCloudShadeUnit = 5; // the surface shaders' others

// Which of a range's draws draw() draws, when there is water: it goes between the solid scene and what is blended.
enum class Pick { All, Solid, Water, Blended };

// The whole-target passes after the scene (post_passes.inc) and the targets they draw.
enum Filter : unsigned {
    DepthCopy, Ambient, BloomDown, BloomUp, Finish, Edges, Weights, Mix, Easu, Rcas, HudComposite, FogMarch, FogOver,
    SkyCover, SunShafts,
    kFilters
};
enum Image : unsigned {
    ReverseZ, Occlusion, Bloom0, Graded = Bloom0 + 6, EdgeMap, WeightMap, Blended, Upscaled, FogHalf, CoverMap, ShaftsMap,
    kImages
};

struct Target {
    GLuint fbo = 0, texture = 0, depth = 0;
    GLsizei width = 0, height = 0;
};

// A multisampled scene's renderbuffers, and what they were asked for. One sample (no buffers) when refused.
struct Multisample {
    GLuint fbo = 0, colour = 0, depth = 0;
    GLsizei width = 0, height = 0, samples = 1;
    GLenum format = 0;
    std::uint32_t asked = 0;
};

// The zone's programs (zone_passes.inc): its colour pass, the depth pre-pass's, the sun's casters, the lamps' cubes
// and the reflection.
enum ZoneProgram : unsigned { ZoneScene, ZoneDepthPass, ZoneCaster, ZoneLamp, ZoneMirror, kZonePrograms };
struct ZoneShader {
    GLuint id = 0;
    GLint slots = -1, at = -1, lamp_shadows_at = -1; // the uniforms zone_slots[0], zone_at and lamp_shadows_at
    GLint coverage = -1;                             // kAlphaToCoverage (shaders/coverage.glsl)
    GLint scene_pass = -1;                           // kScenePass (shaders/ao_share.glsl)
};
// The objects' programs (object_passes.inc): their colour pass, the sun's casters, the lamps' cubes and the
// reflection. They use ZoneShader's `at` (zone_at, the light grid's place) and `lamp_shadows_at`, none of `slots`.
enum ObjectProgram : unsigned { ObjectScene, ObjectCaster, ObjectLamp, ObjectMirror, kObjectPrograms };
// The characters' programs (actor_passes.inc): the scene passes (regular, additive, and each with Character Lamp Light),
// the sun's casters, the lamps' cubes and the reflection.
enum ActorProgram : unsigned {
    ActorScene, ActorAdditive, ActorSceneLamps, ActorAdditiveLamps, ActorCaster, ActorLamp, ActorMirror, kActorPrograms
};
struct ActorShader {
    GLuint id = 0;
    GLint at = -1, lamp_shadows_at = -1, bone_count = -1, coverage = -1;
    GLint scene_pass = -1; // kScenePass (shaders/ao_share.glsl)
};

struct Renderer {
    // The context is private to this device. Destroying it last also releases
    // outstanding GL objects on partial initialisation or a lost device.
    platform::OpenGLContext context;
    Functions gl;
    Device device{this, upload_buffer, upload_texture, release_buffer, release_texture, submit, upload_mips};
    std::unordered_map<std::uint64_t, Storage> buffers;
    std::unordered_map<std::uint64_t, GLuint> textures;
    std::uint64_t next_id = 1;
    bool lost = false;
    static constexpr unsigned kUncheckedFrames = 600;
    unsigned unchecked = kUncheckedFrames; // frames since check_often last read the errors; the first one reads them
    GLenum (GL_APIENTRY* reset_status)() = nullptr; // null: the driver cannot tell
    Program classic, caster, surface, water, post;
    Target shadow, mirror, scene, capture, hud;
    bool hud_painted = false;
    Pick pick = Pick::All;
    bool sky_drawn = false, skyline_drawn = false; // the atmosphere stands in for the host's sky draws
    GLuint geometry_vao = 0, fullscreen_vao = 0;
    GLint texture_limit = 0, target_limit = 0, layer_limit = 0;
    GLint block_limit = 0, block_alignment = 1;
    GLuint framebuffer = 0, colour = 0, depth = 0;
    GLint anisotropy = 1;
    // The flora and the rings (flora_passes.inc, ring_passes.inc), made when a frame first has them.
    GLuint flora_program = 0, lawn_program = 0, ring_program = 0;
    GLuint flora_vao = 0, ring_vao = 0, plants = 0, flora_corners = 0, ring_instances = 0;
    std::array<GLuint, kBlocks> blocks{};
    // The zone (zone_passes.inc), made when a frame first has one.
    std::array<ZoneShader, kZonePrograms> zone_programs{};
    std::size_t zone_push_stride = 0;
    GLuint zone_vao = 0, zone_pushes = 0, zone_scene = 0, zone_caster_scene = 0, zone_grid = 0, zone_frame = 0,
           zone_no_shadow = 0;
    std::array<std::uint64_t, 3> zone_grid_ids{};
    bool zone_grid_made = false;
    std::array<std::uint32_t, 4> zone_at{};
    std::uint32_t zone_lamp_shadows_at = 0;
    std::vector<std::byte> zone_push_bytes;
    std::vector<std::uint32_t> frame_data;
    std::uint32_t zone_frame_rows = 0, object_frame_rows = 0, actor_frame_rows = 0;
    const Zone* zone = nullptr; // this frame's, null with none (prepare_zone)
    // The zone lights' shadow cubes (rhi::Effects::lamp_size, zone_passes.inc), kept between frames.
    static constexpr std::uint32_t kLampFaces = 6;
    GLuint lamp_map = 0, lamp_fbo = 0, lamp_copy_fbo = 0;
    std::uint32_t lamp_size = 0, lamp_cubes = 0;
    std::uint32_t lamp_refused_size = 0, lamp_refused_cubes = 0;
    // The objects (object_passes.inc), made when a frame first has them. The textures and the light grid's units are
    // the zone's. Each part has its push block and its matrix in object_pushes, each at its own aligned offset.
    std::array<ZoneShader, kObjectPrograms> object_programs{};
    std::size_t object_push_stride = 0, object_matrix_stride = 0;
    GLuint object_vao = 0, object_pushes = 0, object_lighting = 0, object_frame = 0;
    std::uint32_t object_lamp_shadows_at = 0;
    std::vector<std::byte> object_push_bytes;
    const Objects* objects = nullptr; // this frame's, null with none (prepare_objects)
    // The characters (actor_passes.inc), made when a frame first has them. Each program compiles when first used.
    std::array<ActorShader, kActorPrograms> actor_programs{};
    std::size_t actor_push_stride = 0, actor_instance_stride = 0, actor_view_stride = 0;
    GLuint actor_vao = 0, actor_pushes = 0, actor_views = 0, actor_lighting = 0, actor_bones = 0, actor_frame = 0;
    std::uint32_t actor_bone_rows = 0, actor_bone_count = 0, actor_lamp_shadows_at = 0;
    std::vector<std::byte> actor_push_bytes, actor_view_bytes;
    const Actors* actors = nullptr; // this frame's, null with none (prepare_actors)
    // The particles (particle_passes.inc), made when a frame first has them.
    GLuint particle_program = 0, particle_vao = 0, particle_vertices = 0;
    GLint particle_slots = -1;
    const Particles* particles = nullptr; // this frame's, null with none (prepare_particles)
    // What the zone's shaders read, set by modern() and render() each frame: 0 where there is none.
    GLuint zone_scene_color = 0, zone_scene_depth = 0, zone_clouds = 0, zone_shadow_map = 0, zone_reflection = 0;
    GLuint picture_sampler = 0, shadow_sampler = 0;
    Target ring_depth; // the world's depth before its characters: only fbo and depth
    GLenum ring_depth_format = 0;
    std::vector<std::byte> sorted_plants;
    std::array<GLuint, kFilters> filters{};
    std::uint32_t smaa_preset = 0; // the one Edges and Weights are built for
    std::array<Target, kImages> images;
    GLuint area_map = 0, search_map = 0, blank = 0, blank_counts = 0, clear_sky = 0;
    GLuint fog_field = 0; // the fog past the zone's edge (ZoneFog::field)
    std::uint64_t fog_revision = 0;
    std::uint32_t frames = 0;
    // The sky (sky_passes.inc).
    GLuint atmosphere = 0, cloud_march = 0, cloud_shade = 0;
    GLuint cloud_shape = 0, cloud_detail = 0;
    Target cloud_weather, cloud_shadow;
    std::array<Target, 2> cloud_views;
    unsigned cloud_view = 0; // the last one drawn
    bool cloud_history = false;
    GLsizei width = 0, height = 0; // the window's
    // The scene's size: the window's, less at a render scale (rhi::Effects::render_scale).
    GLsizei view_w = 0, view_h = 0;
    GLuint scene_draw = 0;    // the framebuffer the scene is drawn into: multisample's, else scene's or the window's
    bool scale_clips = false; // the draws' scissors are the window's pixels, to be fitted to the scene
    Multisample multisample;
    GLint sample_limit = 0;
    std::vector<std::byte> flora_frame_bytes;

    explicit Renderer(const DeviceOptions& options) : context(options.sdl_window, options.vsync != 0) {
#if defined(__EMSCRIPTEN__)
        GLint major = 0;
        gl.GetIntegerv(GL_MAJOR_VERSION, &major);
        if (major < 3) throw std::runtime_error("Requires WebGL 2");
#else
        GLint major = 0, minor = 0, profile = 0;
        gl.GetIntegerv(GL_MAJOR_VERSION, &major);
        gl.GetIntegerv(GL_MINOR_VERSION, &minor);
        gl.GetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
        if (major < 3 || (major == 3 && minor < 3) || !(profile & GL_CONTEXT_CORE_PROFILE_BIT))
            throw std::runtime_error("Requires OpenGL 3.3 Core");
        if (platform::OpenGLContext::extension("GL_ARB_robustness"))
            reset_status = platform::OpenGLContext::procedure<PFNGLGETGRAPHICSRESETSTATUSARBPROC>("glGetGraphicsResetStatusARB");
        gl.Disable(GL_FRAMEBUFFER_SRGB);
#endif
        gl.GetIntegerv(GL_MAX_TEXTURE_SIZE, &texture_limit);
        gl.GetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &block_limit);
        gl.GetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &block_alignment);
        gl.GetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &target_limit);
        gl.GetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS, &layer_limit);
        gl.GetIntegerv(GL_MAX_SAMPLES, &sample_limit);
        if (platform::OpenGLContext::extension("GL_EXT_texture_filter_anisotropic")) {
            gl.GetIntegerv(kMaxAnisotropyLimit, &anisotropy);
            anisotropy = std::clamp(anisotropy, 1, 8); // the other renderers' most
        }

        classic = link(kVertex, kFragment);
        caster = link(kShadowVertex, kShadowFragment);
        surface = link(kVertex, kSurfaceFragment);
        gl.Uniform1i(gl.GetUniformLocation(surface.id, "modern"), 1);
        gl.Uniform1i(gl.GetUniformLocation(surface.id, "shadowMap"), 1);
        gl.Uniform1i(gl.GetUniformLocation(surface.id, "mirrorMap"), 2);
        gl.Uniform1i(gl.GetUniformLocation(surface.id, "cloudShade"), kCloudShadeUnit);
        post = link(kPostVertex, kPostFragment);
        gl.Uniform1i(gl.GetUniformLocation(post.id, "depthMap"), 1);

        gl.GenVertexArrays(1, &fullscreen_vao);
        gl.GenVertexArrays(1, &geometry_vao);
        gl.BindVertexArray(geometry_vao);
        for (GLuint i = 0; i < 4; ++i) gl.EnableVertexAttribArray(i);
        gl.GenFramebuffers(1, &framebuffer);
        gl.GenRenderbuffers(1, &colour);
        gl.GenRenderbuffers(1, &depth);
        gl.Disable(GL_DITHER);
        gl.DepthFunc(GL_LEQUAL);
        if (gl.GetError() != GL_NO_ERROR) throw std::runtime_error("Could not initialise OpenGL render state");
    }

    Program link(const char* vertex, const char* fragment) {
        const GLuint program = gl.CreateProgram();
        attach(program, GL_VERTEX_SHADER, vertex);
        attach(program, GL_FRAGMENT_SHADER, fragment);
        gl.LinkProgram(program);
        GLint linked = GL_FALSE;
        gl.GetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            char log[512]{};
            gl.GetProgramInfoLog(program, sizeof(log), nullptr, log);
            throw std::runtime_error(log);
        }
        gl.UseProgram(program);
        // Image and sceneMap use the default sampler unit zero.
        return {program, gl.GetUniformLocation(program, "transform"), gl.GetUniformLocation(program, "light"),
                gl.GetUniformLocation(program, "cutout"), gl.GetUniformLocation(program, "env[0]"),
                gl.GetUniformLocation(program, "available"), gl.GetUniformLocation(program, "postSettings")};
    }

    void attach(GLuint program, GLenum stage, const char* source) {
        const auto shader = gl.CreateShader(stage);
        std::string text = opengl::with_shadow_stubs(source);
        if constexpr (kWeb) // the same shaders pass as GLSL ES 3.00, which wants its precisions named
            text.replace(0, text.find('\n'), "#version 300 es\nprecision highp float;\nprecision highp int;\n"
                                             "precision highp sampler2D;\nprecision highp sampler3D;\n"
                                             "precision highp usampler2D;\nprecision highp sampler2DShadow;\n"
                                             "precision highp sampler2DArray;\nprecision highp sampler2DArrayShadow;");
        source = text.c_str();
        gl.ShaderSource(shader, 1, &source, nullptr);
        gl.CompileShader(shader);
        GLint compiled = GL_FALSE;
        gl.GetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
        if (!compiled) {
            char log[512]{};
            gl.GetShaderInfoLog(shader, sizeof(log), nullptr, log);
            throw std::runtime_error(log);
        }
        gl.AttachShader(program, shader);
        gl.DeleteShader(shader);
    }

    bool activate(Error& error) {
        error = {};
        if (!lost && context.current()) return true;
        report(error, lost ? "Context lost" : context.error());
        lost = true;
        error.status = Status::DeviceLost;
        return false;
    }

    Status check(Error& error) {
        // GL may hold several errors: one left behind would fail the next call. A lost context may answer with its own
        // error for ever, so the reading stops there.
        const GLenum first = gl.GetError();
        GLenum last = first;
        while (last != GL_NO_ERROR && last != kContextLost) last = gl.GetError();
        const GLenum reset = reset_status ? reset_status() : GL_NO_ERROR;
        lost = last == kContextLost || reset != GL_NO_ERROR;
        if (first == GL_NO_ERROR && !lost) return Status::Ok;
        if (first == GL_NO_ERROR) std::snprintf(error.text, sizeof(error.text), "OpenGL context reset 0x%04x", reset);
        else std::snprintf(error.text, sizeof(error.text), "OpenGL error 0x%04x", first);
        error.status = lost ? Status::DeviceLost : Status::Failed;
        return error.status;
    }

    // For what happens in every frame. In a browser glGetError waits until the graphics process has drawn all it was
    // given, so the program and the card would take turns. Only the loss of the context is asked each time there, which
    // costs nothing; any other error waits in GL's queue for the next frame that looks.
    Status check_often(Error& error) {
#if defined(__EMSCRIPTEN__)
        if (!emscripten_is_webgl_context_lost(emscripten_webgl_get_current_context()) && unchecked < kUncheckedFrames)
            return Status::Ok;
        unchecked = 0;
#endif
        return check(error);
    }

    static Buffer upload_buffer(void* self, BufferKind kind, const void* data, std::uint64_t bytes, Error& error) {
        auto& r = *static_cast<Renderer*>(self);
        if (!r.activate(error)) return {};
        // A frame's buffer (FrameVertex, FrameIndex) is an ordinary one here, only hinted as streamed.
        const bool frame = kind == BufferKind::FrameVertex || kind == BufferKind::FrameIndex;
        if (kind == BufferKind::FrameVertex) kind = BufferKind::Vertex;
        if (kind == BufferKind::FrameIndex) kind = BufferKind::Index;
        // Raw is counted in bytes (a multiple of four), the others in vertices or indices.
        const bool raw = kind == BufferKind::Raw;
        const std::size_t stride = kind == BufferKind::Vertex ? sizeof(Vertex) : raw ? std::size_t{4} : sizeof(std::uint32_t);
        if ((kind != BufferKind::Vertex && kind != BufferKind::Index && !raw) || !data || !bytes || bytes % stride ||
            bytes > static_cast<std::uint64_t>(std::numeric_limits<GLsizeiptr>::max()) - 15) {
            report(error, "Invalid buffer upload");
            return {};
        }
        const auto id = r.next_id++;
        try {
            auto& item = r.buffers[id];
            item.kind = kind;
            item.count = raw ? bytes : bytes / stride;
            r.gl.GenBuffers(1, &item.object);
            // WebGL keeps a buffer to the kind it was first bound as. An index binding belongs to the vertex array.
            GLenum slot = GL_ARRAY_BUFFER;
            if constexpr (kWeb) {
                if (kind == BufferKind::Index) slot = GL_ELEMENT_ARRAY_BUFFER;
            }
            if (slot == GL_ELEMENT_ARRAY_BUFFER) r.gl.BindVertexArray(0);
            r.gl.BindBuffer(slot, item.object);
            if (raw) {
                // Rounded up to 16 bytes, so that it can be copied whole into a texture of 16-byte texels.
                const std::uint64_t padded = (bytes + 15) & ~std::uint64_t{15};
                r.gl.BufferData(slot, static_cast<GLsizeiptr>(padded), nullptr, GL_STATIC_DRAW);
                r.gl.BufferSubData(slot, 0, static_cast<GLsizeiptr>(bytes), data);
            } else {
                r.gl.BufferData(slot, static_cast<GLsizeiptr>(bytes), data, frame ? GL_STREAM_DRAW : GL_STATIC_DRAW);
            }
            if (r.check_often(error) == Status::Ok) return {id};
            release_buffer(self, {id});
        } catch (...) {
            report(error, "Could not allocate buffer record");
        }
        return {};
    }

    static Texture upload_texture(void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba, Error& error) {
        return upload_mips(self, w, h, &rgba, 1, error);
    }

    static Texture upload_mips(void* self, std::uint32_t w, std::uint32_t h,
                               const std::uint8_t* const* levels, std::uint32_t count, Error& error) {
        auto& r = *static_cast<Renderer*>(self);
        if (!r.activate(error)) return {};
        const auto limit = static_cast<std::uint32_t>(r.texture_limit);
        if (!levels || !count || !w || !h || w > limit || h > limit || std::uint64_t{w} * h > SIZE_MAX / 4 ||
            count > static_cast<std::uint32_t>(std::bit_width(std::max(w, h))) ||
            std::any_of(levels, levels + count, [](const auto* pixels) { return !pixels; })) {
            report(error, "Invalid texture upload");
            return {};
        }
        const auto id = r.next_id++;
        try {
            auto& texture = r.textures[id];
            r.gl.GenTextures(1, &texture);
            r.gl.BindTexture(GL_TEXTURE_2D, texture);
            r.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(count - 1));
            r.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, count > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
            r.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            // Ground seen at a slant stays sharp, as the other renderers' does.
            if (count > 1 && r.anisotropy > 1) r.gl.TexParameteri(GL_TEXTURE_2D, kMaxAnisotropy, r.anisotropy);
            r.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
            r.gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
            for (std::uint32_t i = 0; i < count; ++i) {
                r.gl.TexImage2D(GL_TEXTURE_2D, static_cast<GLint>(i), GL_RGBA8,
                                static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, GL_RGBA, GL_UNSIGNED_BYTE, levels[i]);
                w = std::max(1u, w / 2);
                h = std::max(1u, h / 2);
            }
            if (r.check_often(error) == Status::Ok) return {id};
            release_texture(self, {id});
        } catch (...) {
            report(error, "Could not allocate texture record");
        }
        return {};
    }

    static void release_buffer(void* self, Buffer handle) {
        auto& r = *static_cast<Renderer*>(self);
        const auto it = r.buffers.find(handle.id);
        if (it == r.buffers.end()) return;
        if (!r.lost && r.context.current()) r.gl.DeleteBuffers(1, &it->second.object);
        r.buffers.erase(it);
    }

    static void release_texture(void* self, Texture handle) {
        auto& r = *static_cast<Renderer*>(self);
        const auto it = r.textures.find(handle.id);
        if (it == r.textures.end()) return;
        if (!r.lost && r.context.current()) r.gl.DeleteTextures(1, &it->second);
        r.textures.erase(it);
    }

    // Keep capture independent of the window system's alpha, colour format and pixel density.
    Status target(const Frame& frame, Error& error) {
        gl.BindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        const auto w = static_cast<GLsizei>(frame.width), h = static_cast<GLsizei>(frame.height);
        if (w == width && h == height) return Status::Ok;
        width = height = 0;
        const auto allocate = [&](GLuint object, GLenum format, GLenum attachment) {
            gl.BindRenderbuffer(GL_RENDERBUFFER, object);
            gl.RenderbufferStorage(GL_RENDERBUFFER, format, w, h);
            gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, attachment, GL_RENDERBUFFER, object);
        };
        allocate(colour, GL_RGBA8, GL_COLOR_ATTACHMENT0);
        allocate(depth, GL_DEPTH_COMPONENT24, GL_DEPTH_ATTACHMENT);
        const auto complete = gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
        if (const auto status = check(error); status != Status::Ok) return status;
        if (complete != GL_FRAMEBUFFER_COMPLETE) {
            report(error, "Incomplete framebuffer");
            return Status::Failed;
        }
        width = w;
        height = h;
        return Status::Ok;
    }

    void release(Target& pass) {
        if (!pass.fbo) return;
        gl.DeleteFramebuffers(1, &pass.fbo);
        gl.DeleteTextures(1, &pass.texture);
        if (pass.depth) gl.DeleteTextures(1, &pass.depth);
        pass = {};
    }

    void release_multisample() {
        if (multisample.fbo) {
            gl.DeleteFramebuffers(1, &multisample.fbo);
            gl.DeleteRenderbuffers(1, &multisample.colour);
            gl.DeleteRenderbuffers(1, &multisample.depth);
        }
        multisample = {};
    }

    // The buffers of a scene of `request` samples (rhi::Frame::msaa): 4 or 2, at most what was asked, made again when
    // that, the size or the format changes. One sample, and no buffers, when not asked or when the context refuses,
    // which is not tried again until one of those changes.
    Status multisample_scene(std::uint32_t request, GLenum format, GLenum depth_format, GLsizei w, GLsizei h,
                             Error& error) {
        if (request < 2) {
            release_multisample();
            return Status::Ok;
        }
        if (multisample.asked == request && multisample.format == format && multisample.width == w &&
            multisample.height == h)
            return Status::Ok;
        release_multisample();
        if (const auto status = check(error); status != Status::Ok) return status; // what follows reads its own errors
        Multisample made;
        for (const GLsizei count : {4, 2}) {
            if (static_cast<std::uint32_t>(count) > request || count > sample_limit) continue;
            gl.GenFramebuffers(1, &multisample.fbo);
            gl.GenRenderbuffers(1, &multisample.colour);
            gl.GenRenderbuffers(1, &multisample.depth);
            gl.BindFramebuffer(GL_FRAMEBUFFER, multisample.fbo);
            gl.BindRenderbuffer(GL_RENDERBUFFER, multisample.colour);
            gl.RenderbufferStorageMultisample(GL_RENDERBUFFER, count, format, w, h);
            gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, multisample.colour);
            gl.BindRenderbuffer(GL_RENDERBUFFER, multisample.depth);
            gl.RenderbufferStorageMultisample(GL_RENDERBUFFER, count, depth_format, w, h);
            gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, multisample.depth);
            const bool complete = gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
            const auto status = check(error);
            if (status == Status::DeviceLost) return status;
            error = {};
            if (status == Status::Ok && complete) {
                made = multisample;
                made.samples = count;
                break;
            }
            release_multisample();
        }
        made.asked = request;
        made.format = format;
        made.width = w;
        made.height = h;
        multisample = made;
        return Status::Ok;
    }

    // A multisampled scene's buffers resolved into `to`, which is left bound.
    void resolve_scene(GLuint to, GLbitfield what) {
        if (multisample.samples > 1) {
            gl.Disable(GL_SCISSOR_TEST);
            gl.BindFramebuffer(GL_READ_FRAMEBUFFER, multisample.fbo);
            gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, to);
            gl.BlitFramebuffer(0, 0, view_w, view_h, 0, 0, view_w, view_h, what, GL_NEAREST);
        }
        gl.BindFramebuffer(GL_FRAMEBUFFER, to);
    }

    // Alpha-to-coverage for a multisampled scene's opaque draws: the shader's switch (shaders/coverage.glsl, at
    // `location` in the bound program) and GL's go together.
    void cover_alpha(GLint location, bool on) {
        if (location >= 0) gl.Uniform1i(location, on);
        if (on) gl.Enable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        else gl.Disable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    }

    // The bound framebuffer has no colour.
    void depth_only_target() {
#if defined(__EMSCRIPTEN__)
        const GLenum none = GL_NONE;
        gl.DrawBuffers(1, &none);
#else
        gl.DrawBuffer(GL_NONE);
#endif
        gl.ReadBuffer(GL_NONE);
    }

    // The post pass reuses the shadow sampler slot for scene depth, as a 2D texture. `layered`, with `depth_only`: the
    // depth is a GL_TEXTURE_2D_ARRAY of one layer (the sun's shadow map, which zone.frag and the flora read as one).
    Status begin_pass(Target& pass, GLsizei w, GLsizei h, bool depth_only, Error& error, bool layered = false,
                      bool clear = true) {
        if (!pass.fbo) {
            gl.GenFramebuffers(1, &pass.fbo);
            gl.GenTextures(1, &pass.texture);
            if (!depth_only) gl.GenTextures(1, &pass.depth);
        }
        gl.BindFramebuffer(GL_FRAMEBUFFER, pass.fbo);
        if (pass.width != w || pass.height != h) {
            pass.width = pass.height = 0;
            const bool array = depth_only && layered;
            const GLenum shape = array ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
            gl.BindTexture(shape, pass.texture);
            const GLint filter = depth_only ? GL_NEAREST : GL_LINEAR;
            gl.TexParameteri(shape, GL_TEXTURE_MIN_FILTER, filter);
            gl.TexParameteri(shape, GL_TEXTURE_MAG_FILTER, filter);
            gl.TexParameteri(shape, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            gl.TexParameteri(shape, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            if (array)
                gl.TexImage3D(shape, 0, GL_DEPTH_COMPONENT32F, w, h, 1, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
            else
                gl.TexImage2D(shape, 0, depth_only ? GL_DEPTH_COMPONENT32F : GL_RGBA16F, w, h, 0,
                              depth_only ? GL_DEPTH_COMPONENT : GL_RGBA, GL_FLOAT, nullptr);
            gl.BindTexture(shape, 0);
            if (array)
                gl.FramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, pass.texture, 0, 0);
            else
                gl.FramebufferTexture2D(GL_FRAMEBUFFER, depth_only ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0,
                                        GL_TEXTURE_2D, pass.texture, 0);
            if (depth_only) {
                depth_only_target();
            } else {
                gl.BindTexture(GL_TEXTURE_2D, pass.depth);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                gl.TexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, w, h, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
                gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, pass.depth, 0);
            }
            const auto complete = gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
            if (const auto status = check(error); status != Status::Ok) return status;
            if (complete != GL_FRAMEBUFFER_COMPLETE) {
                report(error, depth_only ? "Incomplete shadow map" : "Incomplete HDR framebuffer");
                return Status::Failed;
            }
            pass.width = w;
            pass.height = h;
        }
        gl.Viewport(0, 0, w, h);
        gl.Disable(GL_SCISSOR_TEST);
        gl.DepthMask(GL_TRUE);
        if (clear) gl.Clear(depth_only ? GL_DEPTH_BUFFER_BIT : GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT);
        return Status::Ok;
    }

    void set_blend(Blend blend, GLint cutout) {
        const bool write = blend == Blend::Opaque || blend == Blend::Cutout;
        gl.Uniform1i(cutout, blend == Blend::Cutout);
        gl.DepthMask(write ? GL_TRUE : GL_FALSE);
        if (blend == Blend::Overlay) gl.Disable(GL_DEPTH_TEST);
        else gl.Enable(GL_DEPTH_TEST);
        if (write) {
            gl.Disable(GL_BLEND);
        } else {
            gl.Enable(GL_BLEND);
            gl.BlendFuncSeparate(GL_SRC_ALPHA, blend == Blend::Additive ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA,
                                 GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        }
    }

    void bind_vertices(GLuint object, std::int32_t first = 0) {
        gl.BindBuffer(GL_ARRAY_BUFFER, object);
        const auto at = [first](std::size_t field) {
            return reinterpret_cast<const void*>(static_cast<std::intptr_t>(first) * static_cast<std::intptr_t>(sizeof(Vertex)) +
                                                 static_cast<std::intptr_t>(field));
        };
        gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(0));
        gl.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(offsetof(Vertex, u)));
        gl.VertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), at(offsetof(Vertex, r)));
        gl.VertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex), at(offsetof(Vertex, nx)));
    }

    bool left_out(const Draw& d) const {
        const float kind = d.light[15];
        if ((sky_drawn && kind == 7.0f) || (skyline_drawn && kind == 13.0f)) return true;
        if (pick == Pick::All) return false;
        if (kind == 3.0f) return pick != Pick::Water;
        const bool solid = d.blend == Blend::Opaque || d.blend == Blend::Cutout || kind == 7.0f || kind == 8.0f;
        return pick != (solid ? Pick::Solid : Pick::Blended);
    }

    Status draw(const Program& program, const Frame& frame, std::uint32_t begin, std::uint32_t end,
                GLsizei pass_width, GLsizei pass_height, Error& error) {
        if (begin == end) return Status::Ok;
        gl.UseProgram(program.id);
        gl.BindVertexArray(geometry_vao);
        const auto extent_x = static_cast<std::uint32_t>(pass_width), extent_y = static_cast<std::uint32_t>(pass_height);
        GLuint vertices = 0, indices = 0, texture = 0;
        std::int32_t first_vertex = 0;
        const Draw* previous = nullptr;
        bool clipped = false;
        for (std::uint32_t i = begin; i < end; ++i) {
            const Draw& d = frame.draws[i];
            if (!d.index_count || left_out(d)) continue;
            const auto vb = buffers.find(d.vertices.id), ib = buffers.find(d.indices.id);
            const auto tex = textures.find(d.texture.id);
            if (vb == buffers.end() || vb->second.kind != BufferKind::Vertex ||
                ib == buffers.end() || ib->second.kind != BufferKind::Index || tex == textures.end() ||
                std::uint64_t{d.first_index} + d.index_count > ib->second.count ||
                d.index_count > static_cast<std::uint32_t>(std::numeric_limits<GLsizei>::max()) ||
                d.blend > Blend::Overlay) {
                report(error, "Invalid draw or released resource");
                return Status::Failed;
            }
            if (d.width && d.height) {
                // At a render scale the scene's clips are the window's: scaled to it, as the Direct3D 12 module does.
                const auto bound_x = scale_clips ? static_cast<std::uint32_t>(width) : extent_x;
                const auto bound_y = scale_clips ? static_cast<std::uint32_t>(height) : extent_y;
                if (d.x >= bound_x || d.y >= bound_y) continue;
                auto left = d.x, top = d.y;
                auto right = d.x + std::min(d.width, bound_x - d.x), bottom = d.y + std::min(d.height, bound_y - d.y);
                if (scale_clips) {
                    const auto fit = [](std::uint32_t p, std::uint32_t from, std::uint32_t to) {
                        return static_cast<std::uint32_t>((std::uint64_t{p} * to + from / 2) / from);
                    };
                    left = fit(left, bound_x, extent_x);
                    right = fit(right, bound_x, extent_x);
                    top = fit(top, bound_y, extent_y);
                    bottom = fit(bottom, bound_y, extent_y);
                }
                if (!clipped) gl.Enable(GL_SCISSOR_TEST);
                clipped = true;
                gl.Scissor(static_cast<GLint>(left), static_cast<GLint>(top),
                           static_cast<GLsizei>(right - left), static_cast<GLsizei>(bottom - top));
            } else if (clipped) {
                gl.Disable(GL_SCISSOR_TEST);
                clipped = false;
            }
            if (!previous || d.blend != previous->blend) set_blend(d.blend, program.cutout);
            // The water composites its own background, and leaves the depth to what is blended after it.
            if (pick == Pick::Water) gl.Disable(GL_BLEND), gl.DepthMask(GL_FALSE);
            // WebGL has no base vertex: the attributes start there instead.
            const std::int32_t first = kWeb ? d.vertex_offset : 0;
            if (vertices != vb->second.object || first != first_vertex)
                bind_vertices(vertices = vb->second.object, first_vertex = first);
            if (indices != ib->second.object) gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices = ib->second.object);
            if (texture != tex->second) gl.BindTexture(GL_TEXTURE_2D, texture = tex->second);
            if (!previous || std::memcmp(previous->transform, d.transform, sizeof(d.transform)))
                gl.UniformMatrix4fv(program.transform, 1, GL_FALSE, d.transform);
            if (program.light >= 0 && (!previous || std::memcmp(previous->light, d.light, sizeof(d.light))))
                gl.UniformMatrix4fv(program.light, 1, GL_FALSE, d.light);
            const auto offset = static_cast<std::uintptr_t>(d.first_index) * sizeof(std::uint32_t);
#if defined(__EMSCRIPTEN__)
            gl.DrawElements(GL_TRIANGLES, static_cast<GLsizei>(d.index_count), GL_UNSIGNED_INT,
                            reinterpret_cast<const void*>(offset));
#else
            gl.DrawElementsBaseVertex(GL_TRIANGLES, static_cast<GLsizei>(d.index_count), GL_UNSIGNED_INT,
                                      reinterpret_cast<const void*>(offset), d.vertex_offset);
#endif
            previous = &d;
        }
        if (clipped) gl.Disable(GL_SCISSOR_TEST);
        return Status::Ok;
    }

    GLuint shared_program(const char* vertex, const char* fragment);
    void stream(GLenum slot, GLuint buffer, const void* data, std::size_t bytes);
    void prepare_flora();
    void prepare_shadow_samplers();
    void prepare_post();
    // The zone (zone_passes.inc).
    void prepare_zone_programs();
    void prepare_zone_maps();
    void zone_data_texture(GLuint texture, std::uint32_t rows);
    void upload_frame(GLuint texture, std::uint32_t& capacity, std::uint32_t rows);
    void upload_zone_grid(const Buffer (&grid)[3]);
    const Storage& raw_buffer(std::uint64_t id) const;
    void prepare_zone(const Frame& frame);
    void release_lamp_map();
    void lamp_targets(const Effects& fx);
    void draw_lamps(const Effects& fx);
    void draw_zone_runs(const ZoneRange& range, ZoneProgram kind);
    void draw_zone_shadows();
    Status copy_zone_scene(Error& error);
    // The objects (object_passes.inc).
    void prepare_object_programs();
    void prepare_objects(const Frame& frame);
    void draw_object_parts(const ObjectRange& range, ObjectProgram kind);
    void draw_object_shadows();
    void draw_object_mirror();
    // The characters (actor_passes.inc).
    void prepare_actor_state();
    void prepare_actor_program(ActorProgram kind);
    void prepare_actors(const Frame& frame);
    void draw_actor_parts(const ActorRange& range, ActorProgram kind);
    void draw_actor_shadows();
    void draw_actor_mirror();
    // The particles (particle_passes.inc).
    void prepare_particle_program();
    void prepare_particles(const Frame& frame);
    Status draw_particles(std::uint32_t stream_index, bool modern_scene, std::uint32_t skip, Error& error);
    void draw_flora(const Flora& flora, GLuint shadow_depth);
    Status snapshot_ring_depth(GLuint fbo, GLenum format, Error& error);
    void draw_rings(const Rings& rings, bool modern);
    Status draw_scene(const Program& program, const Frame& frame, std::uint32_t begin, std::uint32_t end, GLuint fbo,
                      GLenum depth_format, GLuint shadow_depth, Error& error);

    // The draws from `begin` that come before the first Overlay.
    static std::uint32_t overlays(const Frame& frame, std::uint32_t begin) {
        while (begin < frame.count && frame.draws[begin].blend != Blend::Overlay) ++begin;
        return begin;
    }

    bool check_hud(const Frame& frame, std::uint32_t overlay_start, Error& error) const {
        const auto& h = frame.hud;
        if (h.mode == kHudDirect) return true;
        if (h.mode > kHudReuse || h.first < overlay_start ||
            std::uint64_t{h.first} + h.count > frame.count ||
            (h.mode == kHudReuse && h.count)) {
            report(error, "Invalid HUD");
            return false;
        }
        return true;
    }

    // The trailing overlays, with the HUD kept as a premultiplied image between repaints (rhi::Hud).
    Status draw_overlays(const Frame& frame, std::uint32_t overlay_start, Error& error) {
        const auto& h = frame.hud;
        if (h.mode == kHudDirect) return draw(classic, frame, overlay_start, frame.count, width, height, error);
        if (hud.width != width || hud.height != height) {
            hud_painted = false;
            image(hud, width, height, GL_RGBA8);
        }
        gl.BindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        gl.Viewport(0, 0, width, height);
        if (auto s = draw(classic, frame, overlay_start, h.first, width, height, error); s != Status::Ok) return s;
        if (h.mode == kHudRepaint) {
            gl.BindFramebuffer(GL_FRAMEBUFFER, hud.fbo);
            gl.Viewport(0, 0, width, height);
            gl.Disable(GL_SCISSOR_TEST);
            gl.ClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            gl.Clear(GL_COLOR_BUFFER_BIT);
            if (auto s = draw(classic, frame, h.first, h.first + h.count, width, height, error); s != Status::Ok)
                return s;
            hud_painted = true;
        }
        if (hud_painted) {
            if (!filters[HudComposite])
                filters[HudComposite] = filter_program(HAILSTONE_SHARED_SHADER HAILSTONE_HUD_CACHE_SHADER, {"hud"});
            const Target output{framebuffer, 0, 0, width, height};
            run_filter(filters[HudComposite], output, nullptr, 0, {hud.texture});
        }
        gl.BindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        gl.Viewport(0, 0, width, height);
        return draw(classic, frame, h.first + h.count, frame.count, width, height, error);
    }

    GLuint filter_program(const char* fragment, std::initializer_list<const char*> maps);
    void image(Target& target, GLsizei w, GLsizei h, GLenum format);
    void release_images();
    void run_filter(GLuint program, const Target& to, const void* push, std::size_t bytes,
                    std::initializer_list<GLuint> maps, GLenum kind = GL_TEXTURE_2D);
    void draw_clouds(const Effects& fx);
    void draw_sky(const Effects& fx);
    bool scene_filtered(const Effects& fx) const;
    void upscale_scene(const Effects& fx, GLuint source);
    void finish_scene(const Frame& frame, std::uint32_t smaa);
    void draw_zone_fog(const ZoneFog& fog, GLuint depth_map);
    void bind_map(GLuint unit, GLuint texture);

    void sample_auxiliary(GLuint shadow_depth, GLuint reflection) {
        gl.ActiveTexture(GL_TEXTURE1);
        gl.BindTexture(GL_TEXTURE_2D_ARRAY, shadow_depth); // the surface shaders' shadowMap: an array of one layer
        gl.ActiveTexture(GL_TEXTURE2);
        gl.BindTexture(GL_TEXTURE_2D, reflection);
        gl.ActiveTexture(GL_TEXTURE0);
    }

    // After the zone's runs: its state put back as the module's own draws assume it. The zone bound its own textures
    // to units 0 to 8, over the surface shaders' shadow map, reflection and cloud shade.
    void zone_done() {
        gl.FrontFace(GL_CCW);
        gl.BindVertexArray(geometry_vao);
        sample_auxiliary(zone_shadow_map, zone_reflection);
        bind_map(kCloudShadeUnit, zone_clouds);
    }

    Status modern(const Frame& frame, const Effects& fx, Error& error) {
        const auto limit = static_cast<std::uint32_t>(texture_limit);
        // The zone's casters need the sun's shadow map as well, with no draws of the host's own in it.
        const bool zone_casters = zone && zone->cascade_count;
        const bool zone_mirror = zone && zone->mirror.count;
        const bool object_casters = objects && objects->cascade_count;
        const bool object_mirror = objects && objects->mirror.count;
        const bool actor_casters = actors && actors->cascade_count;
        const bool actor_mirror = actors && actors->mirror.count;
        const bool sun = fx.shadow_count || fx.shadow_keep || zone_casters || object_casters || actor_casters;
        const bool reflected = fx.reflection_count || zone_mirror || object_mirror || actor_mirror;
        if (frame.width > limit || frame.height > limit ||
            std::uint64_t{fx.shadow_count} + fx.reflection_count > frame.count ||
            fx.shadow_keep > 15 || !(fx.render_scale >= 0.33f && fx.render_scale <= 1.0f) ||
            (sun && (!fx.shadow_size || fx.shadow_size > limit))) {
            report(error, "Invalid effect pass dimensions or draw count");
            return Status::Failed;
        }
        const auto scene_start = fx.shadow_count + fx.reflection_count;
        const auto overlay_start = overlays(frame, scene_start);
        if (!check_hud(frame, overlay_start, error)) return Status::Failed;
        const auto scaled = [&](GLsizei size) {
            return std::max(1, static_cast<GLsizei>(static_cast<float>(size) * fx.render_scale + 0.5f));
        };
        view_w = scaled(width);
        view_h = scaled(height);
        // A temporal frame has one sample, as with the other renderers.
        if (auto s = multisample_scene(fx.temporal ? 1u : frame.msaa, GL_RGBA16F, GL_DEPTH_COMPONENT32F, view_w,
                                       view_h, error);
            s != Status::Ok) return s;
        const auto* c = frame.clear;
        gl.ClearColor(c[0] * c[0], c[1] * c[1], c[2] * c[2], c[3]);
        // A texture is never bound for sampling while its pass is active. The
        // optional maps can disappear for one frame without losing storage.
        sample_auxiliary(0, 0);
        lamp_targets(fx);
        if (lamp_map) draw_lamps(fx);
        if (sun) {
            const auto size = static_cast<GLsizei>(fx.shadow_size);
            // A fresh atlas holds nothing to keep; otherwise clear only the cascades not kept.
            const std::uint32_t keep =
                !shadow.fbo || shadow.width != size || shadow.height != size ? 0u : fx.shadow_keep;
            if (auto s = begin_pass(shadow, size, size, true, error, true, keep == 0); s != Status::Ok) return s;
            if (keep) {
                const GLsizei tile = size / 2;
                gl.Enable(GL_SCISSOR_TEST);
                for (std::uint32_t cascade = 0; cascade < 4; ++cascade) {
                    if (keep & (1u << cascade)) continue;
                    gl.Scissor(static_cast<GLint>(cascade & 1u) * tile, static_cast<GLint>(cascade >> 1) * tile,
                               tile, tile);
                    gl.Clear(GL_DEPTH_BUFFER_BIT);
                }
                gl.Disable(GL_SCISSOR_TEST);
            }
            if (auto s = draw(caster, frame, 0, fx.shadow_count, size, size, error); s != Status::Ok) return s;
            if (zone_casters) {
                draw_zone_shadows();
                zone_done();
            }
            if (object_casters) {
                draw_object_shadows();
                zone_done();
            }
            if (actor_casters) {
                draw_actor_shadows();
                zone_done();
            }
        }
        const auto vectors = static_cast<GLsizei>(std::size(fx.data));
        // The projection terms the water and the full post passes rebuild depth from: previews can omit them.
        const bool full_post = fx.post.depth[3] > 0.0f;
        const bool wet = fx.data[48][1] < 0.0f && std::any_of(frame.draws + scene_start, frame.draws + overlay_start,
                                                              [](const Draw& d) { return d.light[15] == 3.0f; });
        // SMAA stands in for the TAA this module does not have, and for MSAA the context would not give.
        const bool smooth = fx.temporal || (frame.msaa > 1 && multisample.samples == 1);
        const std::uint32_t smaa = !full_post ? 0u : fx.smaa ? std::min(fx.smaa, 4u) : smooth ? 3u : 0u;
        if (fx.clouds.atmosphere[0][3] > 0.0f && fx.clouds.extent[0] > 0 && fx.clouds.extent[1] > 0) draw_clouds(fx);
        else cloud_history = false;
        const bool shaded = cloud_history && fx.clouds.extent[2] > 0;
        std::array<float, sizeof(fx.data) / sizeof(float)> env;
        std::memcpy(env.data(), fx.data, sizeof(env));
        if (view_w != width || view_h != height) { // a pixel of the scene's size
            env[7 * 4] = 1.0f / static_cast<float>(view_w);
            env[7 * 4 + 1] = 1.0f / static_cast<float>(view_h);
        }
        // The shaders' own edge smoothing is for one sample without SMAA.
        if (smaa || multisample.samples > 1) env[9 * 4 + 1] = 0.0f;
        const auto begin_surface = [&](const Program& program, bool shadowed, bool mirrored) {
            gl.UseProgram(program.id);
            gl.Uniform4fv(program.env, vectors, env.data());
            const float settings[4]{shaded ? 1.0f : 0.0f, 0, 0, 0};
            gl.Uniform4fv(program.settings, 1, settings);
            gl.Uniform2i(program.available, shadowed, mirrored);
        };
        zone_clouds = shaded ? cloud_shadow.texture : 0;
        bind_map(kCloudShadeUnit, zone_clouds);
        const GLuint shadow_depth = sun ? shadow.texture : 0;
        zone_shadow_map = shadow_depth;
        begin_surface(surface, shadow_depth != 0, false);
        if (reflected) {
            const auto w = std::max(1, view_w / 2), h = std::max(1, view_h / 2);
            if (auto s = begin_pass(mirror, w, h, false, error); s != Status::Ok) return s;
            sample_auxiliary(shadow_depth, 0);
            if (auto s = draw(surface, frame, fx.shadow_count, scene_start, w, h, error); s != Status::Ok) return s;
            if (zone_mirror) {
                draw_zone_runs(zone->mirror, ZoneMirror);
                zone_done();
            }
            if (object_mirror) {
                draw_object_mirror();
                zone_done();
            }
            if (actor_mirror) {
                draw_actor_mirror();
                zone_done();
            }
        }
        const bool multi = multisample.samples > 1;
        if (auto s = begin_pass(scene, view_w, view_h, false, error, false, !multi); s != Status::Ok) return s;
        scene_draw = multi ? multisample.fbo : scene.fbo;
        if (multi) {
            gl.BindFramebuffer(GL_FRAMEBUFFER, scene_draw);
            gl.Clear(GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT);
        }
        scale_clips = view_w != width || view_h != height;
        if (fx.clouds.atmosphere[0][3] > 0.0f) {
            draw_sky(fx);
            sky_drawn = true;
            skyline_drawn = fx.skyline != nullptr;
        }
        const GLuint reflection = reflected ? mirror.texture : 0;
        zone_reflection = reflection;
        sample_auxiliary(shadow_depth, reflection);
        begin_surface(surface, shadow_depth != 0, reflection != 0);
        const auto scene_pass = [&](Pick part) {
            pick = part;
            return draw_scene(surface, frame, scene_start, overlay_start, scene_draw, GL_DEPTH_COMPONENT32F,
                              shadow_depth, error);
        };
        auto drawn = scene_pass(wet ? Pick::Solid : Pick::All);
        if (drawn == Status::Ok && wet) {
            if (!water.id) {
                water = link(kVertex, kWaterFragment);
                const auto unit = [&](const char* name, GLuint n) {
                    gl.Uniform1i(gl.GetUniformLocation(water.id, name), static_cast<GLint>(n));
                };
                unit("modern", 1);
                unit("shadowMap", 1);
                unit("mirrorMap", 2);
                unit("sceneMap", kSceneUnit);
                unit("sceneDepth", kSceneDepthUnit);
                unit("cloudShade", kCloudShadeUnit);
            }
            if (auto s = begin_pass(capture, view_w, view_h, false, error); s != Status::Ok) return s;
            gl.BindFramebuffer(GL_READ_FRAMEBUFFER, scene_draw); // resolves a multisampled scene
            gl.BlitFramebuffer(0, 0, view_w, view_h, 0, 0, view_w, view_h, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT,
                               GL_NEAREST);
            gl.BindFramebuffer(GL_FRAMEBUFFER, scene_draw);
            sample_auxiliary(shadow_depth, reflection);
            bind_map(kSceneUnit, capture.texture);
            bind_map(kSceneDepthUnit, capture.depth);
            begin_surface(water, shadow_depth != 0, reflection != 0);
            pick = Pick::Water;
            drawn = draw(water, frame, scene_start, overlay_start, view_w, view_h, error);
            bind_map(kSceneUnit, 0);
            bind_map(kSceneDepthUnit, 0);
            // Through draw_scene, for the zone's translucent runs, which belong to this part (or to All).
            if (drawn == Status::Ok) drawn = scene_pass(Pick::Blended);
        }
        pick = Pick::All;
        sky_drawn = skyline_drawn = false;
        scale_clips = false;
        if (drawn != Status::Ok) return drawn;
        resolve_scene(scene.fbo, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        bind_map(kCloudShadeUnit, 0);
        if (full_post) {
            sample_auxiliary(0, 0);
            finish_scene(frame, smaa);
            gl.BindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            gl.Viewport(0, 0, width, height);
            return draw_overlays(frame, overlay_start, error);
        }
        sample_auxiliary(0, 0);
        const bool filtered = scene_filtered(fx);
        if (filtered) image(images[Graded], view_w, view_h, GL_RGBA8);
        gl.BindFramebuffer(GL_FRAMEBUFFER, filtered ? images[Graded].fbo : framebuffer);
        gl.Viewport(0, 0, view_w, view_h);
        gl.Disable(GL_DEPTH_TEST);
        gl.Disable(GL_BLEND);
        gl.DepthMask(GL_FALSE);
        gl.UseProgram(post.id);
        gl.Uniform4fv(post.env, vectors, env.data());
        bind_map(1, scene.depth); // post's depthMap: a 2D texture on the unit the shadow map uses as an array
        gl.BindTexture(GL_TEXTURE_2D, scene.texture);
        gl.BindVertexArray(fullscreen_vao);
        gl.DrawArrays(GL_TRIANGLES, 0, 3);
        bind_map(1, 0);
        gl.BindTexture(GL_TEXTURE_2D, 0);
        if (filtered) upscale_scene(fx, images[Graded].texture);
        gl.BindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        gl.Viewport(0, 0, width, height);
        return draw_overlays(frame, overlay_start, error);
    }

    Status render(const Frame& frame, Error& error) {
        if (!activate(error)) return Status::DeviceLost;
        if (!frame.width || !frame.height) return Status::Skip;
        int window_w = 0, window_h = 0;
        if (!context.size(window_w, window_h)) {
            report(error, context.error());
            return Status::Failed;
        }
        if (window_w <= 0 || window_h <= 0) return Status::Skip;
        const auto limit = static_cast<std::uint32_t>(target_limit);
        if ((frame.count && !frame.draws) || frame.width > limit || frame.height > limit ||
            std::uint64_t{frame.width} * frame.height > SIZE_MAX / 4) {
            report(error, "Invalid frame");
            return Status::Failed;
        }
        if (const auto status = target(frame, error); status != Status::Ok) return status;
        prepare_zone(frame); // zone is null with none
        prepare_objects(frame); // so is objects
        prepare_actors(frame); // and actors
        prepare_particles(frame); // particles is null with none
        zone_scene_color = zone_scene_depth = zone_clouds = zone_shadow_map = zone_reflection = 0;
        view_w = width;
        view_h = height;
        scale_clips = false;
        if (frame.effects) {
            if (auto s = modern(frame, *frame.effects, error); s != Status::Ok) return s;
        } else {
            const auto overlay_start = overlays(frame, 0);
            if (!check_hud(frame, overlay_start, error)) return Status::Failed;
            release(scene);
            release(mirror);
            release(capture);
            release_images();
            release(shadow);
            // A login screen with nothing but the UI needs no samples.
            const bool has_scene = overlay_start > 0 || zone || objects || actors || particles ||
                                   (frame.flora && frame.flora->draw_count) || (frame.rings && frame.rings->count);
            if (auto s = multisample_scene(has_scene ? frame.msaa : 1u, GL_RGBA8, GL_DEPTH_COMPONENT24, width, height,
                                           error);
                s != Status::Ok) return s;
            scene_draw = multisample.samples > 1 ? multisample.fbo : framebuffer;
            gl.BindFramebuffer(GL_FRAMEBUFFER, scene_draw);
            gl.Viewport(0, 0, width, height);
            gl.Disable(GL_SCISSOR_TEST);
            gl.DepthMask(GL_TRUE);
            gl.ClearColor(frame.clear[0], frame.clear[1], frame.clear[2], frame.clear[3]);
            gl.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            if (auto s = draw_scene(classic, frame, 0, overlay_start, scene_draw, GL_DEPTH_COMPONENT24, 0, error);
                s != Status::Ok) return s;
            resolve_scene(framebuffer, GL_COLOR_BUFFER_BIT);
            if (auto s = draw_overlays(frame, overlay_start, error); s != Status::Ok) return s;
        }
        if (frame.capture) {
            gl.ReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, frame.capture);
            if (const auto status = check(error); status != Status::Ok) return status;
        }
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        gl.BlitFramebuffer(0, 0, width, height, 0, window_h, window_w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        ++unchecked;
        if (const auto status = check_often(error); status != Status::Ok) return status;
        if (!context.present()) {
            if (const auto status = check(error); status != Status::Ok) return status;
            report(error, context.error());
            return Status::Failed;
        }
        return Status::Ok;
    }

    static Status submit(void* self, const Frame& frame, Error& error) {
        // OpenGL ES cannot read depth back, and the host only saves work with it, so never take a read.
        if (frame.lamp_read) {
            frame.lamp_read->taken = 0;
            frame.lamp_read->done = 0;
            frame.lamp_read->done_tag = 0;
            frame.lamp_read->size = 0;
            frame.lamp_read->texels = nullptr;
        }
        try {
            return static_cast<Renderer*>(self)->render(frame, error);
        } catch (const std::exception& e) { // a pass's shaders or targets, made when it first runs
            report(error, e.what());
        }
        return error.status = Status::Failed;
    }
};

#include "ring_passes.inc"
#include "flora_passes.inc"
#include "sky_passes.inc"
#include "post_passes.inc"
#include "zone_passes.inc"
#include "object_passes.inc"
#include "actor_passes.inc"
#include "particle_passes.inc"

Device* create(const DeviceOptions& options, Error& error) {
    error = {};
    try {
        auto* renderer = new Renderer(options);
        return &renderer->device;
    } catch (const std::exception& e) {
        report(error, e.what());
    } catch (...) {
        report(error, "Device creation failed");
    }
    return nullptr;
}

void destroy(Device* device) {
    if (device) delete static_cast<Renderer*>(device->self);
}

constexpr Backend kBackend{kVersion, HAILSTONE_BUILD_VERSION, "opengl", create, destroy,
                           kWeb ? Surface::Native : Surface::OpenGL, // the web's canvas is not the window's
                           kDrawsActors | kDrawsZone | kDrawsObjects | kDrawsParticles | kDrawsLampShadows |
                               kCachesHud | kKeepsShadows};
} // namespace
} // namespace hailstone::render::opengl

extern "C"
#if defined(_WIN32)
__declspec(dllexport)
#else
__attribute__((visibility("default")))
#endif
const hailstone::render::rhi::Backend* hailstone_draws() noexcept {
    return &hailstone::render::opengl::kBackend;
}
